// SPDX-FileCopyrightText: 2023 - 2026 UnionTech Software Technology Co., Ltd.
//
// SPDX-License-Identifier: GPL-3.0-or-later

#include "imageprovider.h"
#include "unionimage/unionimage.h"
#include "imagedata/thumbnailcache.h"

#include <QThread>
#include <QThreadPool>
#include <QRunnable>
#include <QDebug>
#include <QLoggingCategory>
#include <QGuiApplication>
#include <QScreen>

Q_DECLARE_LOGGING_CATEGORY(logImageViewer)

static const QString s_tagFrame = "#frame_";
// 默认解码上限（保护内存）；与 QML SourceSizeOptimizer.maxDimension(15000) 对齐，
// 放大场景下允许解码到原图全分辨率
static const int s_defaultMaxDimension = 4096;
static const int s_maxUpgradeDimension = 15000;

/**
   @brief 解析图像处理器 \a id , 取得请求的文件路径 \a filePath 和 \a frameIndex
   @note QML 中使用 ImageProvider 取得图像信息，\a id 格式为 \b{图像路径#frame_帧号} ，例如 "/home/tmp.tif#frame_3" ，
        表示 tmp.tif 图像文件的第四帧图像，这个 id 在 QML 文件中组合。
 */
static void parseProviderID(const QString &id, QString &filePath, int &frameIndex)
{
    // 从后向前查询索引标识
    int index = id.lastIndexOf(QRegularExpression(QString("%1\\d+$").arg(s_tagFrame)));
    // 无 scheme 的裸路径 QUrl::toLocalFile() 返回空串，回退使用原串作为文件路径
    auto toLocalFileOrRaw = [](const QString &rawId) {
        const QUrl url(rawId);
        return url.isLocalFile() ? url.toLocalFile() : rawId;
    };
    if (-1 == index) {
        filePath = toLocalFileOrRaw(id);
        frameIndex = 0;
    } else {
        // 移除 "#frame_" 字段
        filePath = toLocalFileOrRaw(id.left(index));
        frameIndex = id.right(id.size() - index - s_tagFrame.size()).toInt();
    }
}

/**
   @return 读取 \a imagePath 的图像数据并返回
   @param maxDimension 原图任一边超过该值时按比例缩放到该上限
 */
static QImage readNormalImage(const QString &imagePath, int maxDimension = s_defaultMaxDimension)
{
    QImage image;
    QString error;
    if (!LibUnionImage_NameSpace::loadStaticImageFromFile(imagePath, image, error, "", maxDimension)) {
        qCWarning(logImageViewer) << "Failed to load image:" << imagePath << "Error:" << error;
    } else {
        qCDebug(logImageViewer) << "Successfully loaded image:" << imagePath << "Size:" << image.size();
    }
    return image;
}

/**
   @brief 读取 \a imagePath 的图像数据，若 \a targetSize 有效且小于原图，
          则通过 QImageReader::setScaledSize() 让解码器直接输出目标尺寸，
          避免先将完整大图解码到内存再缩放（可节省数十 MB 的临时内存分配）。
          若 QImageReader 不支持该格式，则回退到全图加载路径。
   @return 读取（并按需缩放）后的图像数据
 */
static QImage readNormalImageScaled(const QString &imagePath, const QSize &targetSize)
{
    if (QFileInfo(imagePath).suffix().compare(QStringLiteral("svg"), Qt::CaseInsensitive) == 0) {
        QImage image;
        QString error;
        const int maxDimension = targetSize.isValid()
                ? qBound(s_defaultMaxDimension, qMax(targetSize.width(), targetSize.height()), s_maxUpgradeDimension)
                : s_defaultMaxDimension;
        if (!LibUnionImage_NameSpace::loadSvgImageFromFile(imagePath, image, error, targetSize, maxDimension))
            qCWarning(logImageViewer) << "Failed to render SVG:" << imagePath << "Error:" << error;
        return image;
    }

    if (!targetSize.isValid()) {
        return readNormalImage(imagePath);
    }

    QImageReader reader(imagePath);
    reader.setAutoTransform(true);
    const QSize orig = reader.size();

    // 只有目标尺寸小于原图才使用 setScaledSize，放大则直接走普通路径保证画质
    if (orig.isValid() && (targetSize.width() < orig.width() || targetSize.height() < orig.height())) {
        QSize scaledSize = orig;
        scaledSize.scale(targetSize, Qt::KeepAspectRatio);
        reader.setScaledSize(scaledSize);
        QImage image = reader.read();
        if (!image.isNull()) {
            qCDebug(logImageViewer) << "Loaded image with setScaledSize:" << imagePath
                                    << "orig:" << orig << "loaded:" << image.size();
            return image;
        }
        qCDebug(logImageViewer) << "QImageReader scaled read failed, falling back:" << imagePath;
    }

    // targetSize >= 原图（放大升级）或按需缩放失败，用升级上限避免 4096 截断
    return readNormalImage(imagePath, s_maxUpgradeDimension);
}

/**
   @return 读取图像路径 \a imagePath 和 \a frameIndex 指向的图像信息。
 */
static QImage readMultiImage(const QString &imagePath, int frameIndex)
{
    // 重新设置图像读取类
    QImageReader reader(imagePath);

    if (reader.jumpToImage(frameIndex)) {
        // 读取图像数据
        return reader.read();
    }
    return QImage();
}

/**
   @class AsyncImageResponse
   @brief 异步图像加载应答，在子线程完成图像加载后，通过 finished() 信号报告加载状态。
 */
class AsyncImageResponse : public QQuickImageResponse, public QRunnable
{
public:
    AsyncImageResponse(AsyncImageProvider *p, const QString &i, const QSize &r);
    ~AsyncImageResponse() override;

    QQuickTextureFactory *textureFactory() const override;
    void run() override;

private:
    QImage loadScaleAndCache(const QString &path, int frame, const QSize &targetSize);

    AsyncImageProvider *provider = nullptr;
    QString providerId;
    QSize requestedSize;
    QImage image;
};

AsyncImageResponse::AsyncImageResponse(AsyncImageProvider *p, const QString &i, const QSize &r)
    : provider(p), providerId(i), requestedSize(r)
{
    setAutoDelete(false);
}

AsyncImageResponse::~AsyncImageResponse() { }

QQuickTextureFactory *AsyncImageResponse::textureFactory() const
{
    return QQuickTextureFactory::textureFactoryForImage(image);
}

QImage AsyncImageResponse::loadScaleAndCache(const QString &path, int frame, const QSize &targetSize)
{
    QImage img;
    if (frame) {
        img = readMultiImage(path, frame);
    } else {
        img = readNormalImageScaled(path, targetSize);
    }

    if (!img.isNull() && targetSize.isValid()
        && (img.width() > targetSize.width() || img.height() > targetSize.height())) {
        img = img.scaled(targetSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }

    if (!img.isNull()) {
        provider->imageCache.add(path, frame, img);
    }
    return img;
}

/**
   @brief 线程中执行加载图像
 */
void AsyncImageResponse::run()
{
    QString tempPath;
    int frameIndex;
    parseProviderID(providerId, tempPath, frameIndex);

    qCDebug(logImageViewer) << "Loading image:" << tempPath << "frame:" << frameIndex
                            << "requested size:" << requestedSize;

    image = provider->imageCache.get(tempPath, frameIndex);

    if (!image.isNull()) {
        qCDebug(logImageViewer) << "Using cached image:" << tempPath << "frame:" << frameIndex;
    }

    if (image.isNull()) {
        image = loadScaleAndCache(tempPath, frameIndex, requestedSize);
    } else if (requestedSize.isValid()) {
        if (image.width() > requestedSize.width() || image.height() > requestedSize.height()) {
            image = image.scaled(requestedSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            qCDebug(logImageViewer) << "Scaled cached image to:" << image.size();
        } else if (image.width() < requestedSize.width() && image.height() < requestedSize.height()) {
            qCDebug(logImageViewer) << "Cached image too small:" << image.size()
                                    << "requested:" << requestedSize << ", re-reading from disk";
            provider->imageCache.remove(tempPath, frameIndex);
            image = loadScaleAndCache(tempPath, frameIndex, requestedSize);
        }
    }

    emit finished();
}

/**
   @class ProviderCache
   @brief 图像加载器缓存，存储最近的图像数据并处理旋转等操作
 */
ProviderCache::ProviderCache()
{
    qCDebug(logImageViewer) << "ProviderCache instance created";
}

ProviderCache::~ProviderCache()
{
    qCDebug(logImageViewer) << "ProviderCache instance destroyed";
}

/**
   @brief 将缓存图片重建为目标累计角度。
   @note 待操作的图片必须在缓存中，当前展示的图片必定在缓存中
 */
void ProviderCache::rotateImageCached(int angle, const QString &imagePath, int frameIndex)
{
    qCDebug(logImageViewer) << "ProviderCache::rotateImageCached called for:" << imagePath << "frame:" << frameIndex;
    QMutexLocker _locker(&mutex);
    if (0 == angle) {
        if (imagePath == lastRotatePath && !lastRotateImage.isNull()) {
            imageCache.add(imagePath, frameIndex, lastRotateImage);
            QImage tmpImage = lastRotateImage.scaled(100, 100, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
            ThumbnailCache::instance()->add(imagePath, frameIndex, tmpImage);
        }
        lastRotatePath.clear();
        lastRotateImage = QImage();
        lastRotation = 0;
        qCDebug(logImageViewer) << "Restored base image and cleared rotation state:" << imagePath;
        return;
    }

    QImage image;
    if (imagePath != lastRotatePath) {
        image = imageCache.get(imagePath, frameIndex);

        // 首次处理时记录图像数据，防止多次旋转处理导致图片质量降低
        lastRotateImage = image;
        lastRotatePath = imagePath;
        qCDebug(logImageViewer) << "Starting new rotation:" << imagePath << "angle:" << angle;
    } else {
        image = lastRotateImage;
        qCDebug(logImageViewer) << "Retargeting rotation:" << imagePath << "angle:" << angle;
    }
    lastRotation = angle;
    _locker.unlock();

    if (!image.isNull()) {
        // 360度不执行旋转
        if (!!(lastRotation % 360)) {
            LibUnionImage_NameSpace::rotateImage(lastRotation, image);
            qCDebug(logImageViewer) << "Rotated image:" << imagePath << "angle:" << lastRotation;
        }

        // 更新图片缓存
        imageCache.add(imagePath, frameIndex, image);

        // 同样更新缩略图缓存
        QImage tmpImage = image.scaled(100, 100, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
        ThumbnailCache::instance()->add(imagePath, frameIndex, tmpImage);
    } else {
        qCWarning(logImageViewer) << "Failed to rotate image - image is null:" << imagePath;
    }
    qCDebug(logImageViewer) << "ProviderCache::rotateImageCached finished";
}

/**
   @brief 清除旋转基准，但保留当前缓存图像，用于旋转结果提交到文件后。
 */
void ProviderCache::commitRotationCache()
{
    QMutexLocker _locker(&mutex);
    lastRotatePath.clear();
    lastRotateImage = QImage();
    lastRotation = 0;
}

void ProviderCache::removeImageCache(const QString &imagePath)
{
    qCDebug(logImageViewer) << "Removing image cache:" << imagePath;
    // 直接缓存的图像信息较少，遍历查询是否包含对应的图片
    QList<ThumbnailCache::Key> keys = imageCache.keys();
    for (const ThumbnailCache::Key &key : keys) {
        if (key.first == imagePath) {
            imageCache.remove(key.first, key.second);
        }
    }
    keys = ThumbnailCache::instance()->keys();
    for (const ThumbnailCache::Key &key : keys) {
        if (key.first == imagePath) {
            ThumbnailCache::instance()->remove(key.first, key.second);
        }
    }
    if (lastRotatePath == imagePath) {
        lastRotatePath.clear();
        lastRotateImage = QImage();
        lastRotation = 0;
    }
    qCDebug(logImageViewer) << "ProviderCache::removeImageCache finished";
}

void ProviderCache::renameImageCache(const QString &oldPath, const QString &newPath)
{
    qCDebug(logImageViewer) << "Renaming image cache:" << oldPath << "->" << newPath;
    // 直接缓存的图像信息较少，遍历查询是否包含对应的图片
    QList<ThumbnailCache::Key> keys = imageCache.keys();
    for (const ThumbnailCache::Key &key : keys) {
        if (key.first == oldPath) {
            QImage image = imageCache.take(key.first, key.second);
            imageCache.add(newPath, key.second, image);
        }
    }
    qCDebug(logImageViewer) << "ProviderCache::renameImageCache finished";
}

/**
   @brief 移除图像加载器中的缓存数据
 */
void ProviderCache::clearCache()
{
    qCDebug(logImageViewer) << "ProviderCache::clearCache called";
    QMutexLocker _locker(&mutex);
    imageCache.clear();
    lastRotatePath.clear();
    lastRotateImage = QImage();
    lastRotation = 0;
    qCDebug(logImageViewer) << "ProviderCache::clearCache finished";
}

/**
   @brief 预载图片数据并缓存
 */
void ProviderCache::preloadImage(const QString &)
{
    qCDebug(logImageViewer) << "ProviderCache::preloadImage called";
    // Nothing
}

/**
   @class AsyncImageProvider
   @brief 异步图像加载器，提供主要图像的并行加载，主要用于展示图像的加载，会缓存最近的图像信息。
        缩略图通过 ThumbnailProvider 加载
 */
AsyncImageProvider::AsyncImageProvider()
{
    qCDebug(logImageViewer) << "AsyncImageProvider constructor called.";
    // 缓存最近 3 张图片 + 1 张切换之前的图片
    imageCache.setMaxCost(4);
}

AsyncImageProvider::~AsyncImageProvider()
{
    qCDebug(logImageViewer) << "AsyncImageProvider destructor called.";
}

/**
   @brief 请求图像加载并返回应答，当图像加载成功时，通过接收信号进行实际图像的加载
   @param id            图像索引(0 ~ frameCount - 1)
   @param requestedSize 请求的图像大小
   @return 返回图像加载应答
 */
QQuickImageResponse *AsyncImageProvider::requestImageResponse(const QString &id, const QSize &requestedSize)
{
    qCDebug(logImageViewer) << "requestImageResponse called for id:" << id << "requested size:" << requestedSize;
    AsyncImageResponse *response = new AsyncImageResponse(this, id, requestedSize);
    QThreadPool::globalInstance()->start(response, QThread::HighPriority);
    return response;
}

/**
   @brief 预加载图片 \a filePath 数据并缓存，用于首次打开应用
 */
void AsyncImageProvider::preloadImage(const QString &filePath)
{
    qCDebug(logImageViewer) << "AsyncImageProvider::preloadImage called for:" << filePath;
    // 使用主屏幕分辨率作为预加载尺寸上限，避免将全尺寸大图（可能 35MB）写入缓存。
    // QML 侧 sourceSize 也绑定了 delegate 显示尺寸，两者保持量级一致，缓存命中后无需再缩放。
    QSize displaySize;
    if (QScreen *screen = QGuiApplication::primaryScreen()) {
        displaySize = screen->size();
    }
    AsyncImageResponse *response = new AsyncImageResponse(this, filePath, displaySize);
    response->setAutoDelete(true);
    QThreadPool::globalInstance()->start(response, QThread::TimeCriticalPriority);
    qCDebug(logImageViewer) << "AsyncImageProvider::preloadImage finished";
}

/**
   @class ImageProvider
   @brief 图片加载类，读取图像信息并加载。
   @note 当 QML 中手动设置async时同样可能触发多线程加载
 */
ImageProvider::ImageProvider()
    : QQuickImageProvider(QQmlImageProviderBase::Image)
{
    qCDebug(logImageViewer) << "ImageProvider constructor called.";
    // 与 AsyncImageProvider 保持一致，只缓存少量全尺寸图，避免大量高分辨率图常驻内存
    imageCache.setMaxCost(2);
}

ImageProvider::~ImageProvider()
{
    qCDebug(logImageViewer) << "ImageProvider destructor called.";
}

/**
   @brief 外部请求图像文件中指定帧的图像，指定帧号通过传入的 \a id 进行区分。
        \a id 格式为 \b{图像路径#frame_帧号} ，例如 "/home/tmp.tif#frame_3" ，
        表示 tmp.tif 图像文件的第四帧图像缩略图，这个 id 在 QML 文件中组合。
   @param id            图像索引(0 ~ frameCount - 1)
   @param size          图像的原始大小，有需要时可传出
   @param requestedSize 请求的图像大小
   @return 读取的图像数据
 */
QImage ImageProvider::requestImage(const QString &id, QSize *size, const QSize &requestedSize)
{
    qCDebug(logImageViewer) << "ImageProvider::requestImage called for id:" << id << "requested size:" << requestedSize;
    // 解析id，获取当前读取的文件和图片索引
    QString tempPath;
    int frameIndex;
    parseProviderID(id, tempPath, frameIndex);
    qCDebug(logImageViewer) << "Parsing provider ID: tempPath =" << tempPath << ", frameIndex =" << frameIndex;

    // 判断缓存中是否存在图片
    QImage image = imageCache.get(tempPath, frameIndex);
    if (image.isNull()) {
        qCDebug(logImageViewer) << "Image not found in cache, loading image for:" << tempPath << "frame:" << frameIndex;
        if (frameIndex) {
            image = readMultiImage(tempPath, frameIndex);
            qCDebug(logImageViewer) << "Read multi image for:" << tempPath << "frame:" << frameIndex;
        } else {
            // 按请求尺寸钳制解码上限：小请求用默认值保护内存，大请求随请求增长但不超过升级上限
            int maxDim = qBound(s_defaultMaxDimension,
                                qMax(requestedSize.width(), requestedSize.height()),
                                s_maxUpgradeDimension);
            if (QFileInfo(tempPath).suffix().compare(QStringLiteral("svg"), Qt::CaseInsensitive) == 0)
                image = readNormalImageScaled(tempPath, requestedSize);
            else
                image = readNormalImage(tempPath, maxDim);
            qCDebug(logImageViewer) << "Read normal image for:" << tempPath;
        }

        if (size) {
            *size = image.size();
            qCDebug(logImageViewer) << "Set image size to:" << image.size();
        }

        // 缓存图片信息，即使是异常图片
        imageCache.add(tempPath, frameIndex, image);
        qCDebug(logImageViewer) << "Added image to cache for:" << tempPath << "frame:" << frameIndex;
    } else {
        qCDebug(logImageViewer) << "Using cached image for:" << tempPath << "frame:" << frameIndex;
    }

    // 调整图像大小
    if (!image.isNull() && image.size() != requestedSize && requestedSize.isValid()) {
        image = image.scaled(requestedSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        qCDebug(logImageViewer) << "Scaled image to:" << image.size();
    }

    qCDebug(logImageViewer) << "ImageProvider::requestImage finished for id:" << id;
    return image;
}

/**
   @class MultiThumbnailProvider
   @brief 提供含 *.tif 多页图的缩略图像加载处理类
        通过分割传入的 id ，判断当前读取的文件的行数和图片索引。
        在 QML 中注册的标识为 "multiimage"
   @warning QQuickImageProvider 派生的接口可能多线程调用，必须保证实现函数是可重入的。
   @threadsafe
 */

ThumbnailProvider::ThumbnailProvider()
    : QQuickImageProvider(QQmlImageProviderBase::Image)
{
    qCDebug(logImageViewer) << "ThumbnailProvider constructor called.";
}

ThumbnailProvider::~ThumbnailProvider()
{
    qCDebug(logImageViewer) << "ThumbnailProvider destructor called.";
}

/**
   @brief 外部请求图像文件中指定帧的图像，指定帧号通过传入的 \a id 进行区分。
        \a id 格式为 \b{图像路径#frame_帧号} ，例如 "/home/tmp.tif#frame_3" ，
        表示 tmp.tif 图像文件的第四帧图像缩略图，这个 id 在 QML 文件中组合。
   @param id            图像索引(0 ~ frameCount - 1)
   @param size          图像的原始大小，有需要时可传出
   @param requestedSize 请求的图像大小
   @return 读取的图像数据

   @note 当前需要读取多页图的图像格式仅为 *.tif ，通过默认 QImageReader 即可读取，
        后续其它格式考虑在 LibUnionImage_NameSpace 中添加新的接口。
 */
QImage ThumbnailProvider::requestImage(const QString &id, QSize *size, const QSize &requestedSize)
{
    qCDebug(logImageViewer) << "ThumbnailProvider::requestImage called for id:" << id << "requested size:" << requestedSize;
    // 解析id，获取当前读取的文件和图片索引
    QString tempPath;
    int frameIndex;
    parseProviderID(id, tempPath, frameIndex);

    qCDebug(logImageViewer) << "Requesting thumbnail:" << tempPath << "frame:" << frameIndex
                            << "requested size:" << requestedSize;

    // 判断缓存中是否存在缩略图
    if (ThumbnailCache::instance()->contains(tempPath, frameIndex)) {
        qCDebug(logImageViewer) << "Using cached thumbnail:" << tempPath << "frame:" << frameIndex;
        return ThumbnailCache::instance()->get(tempPath, frameIndex);
    }

    QImage image;
    if (frameIndex) {
        image = readMultiImage(tempPath, frameIndex);
    } else {
        // 使用 setScaledSize() 让解码器直接输出接近缩略图的尺寸，
        // 避免将全尺寸大图（可能数十 MB）加载进内存后再缩放
        if (QFileInfo(tempPath).suffix().compare(QStringLiteral("svg"), Qt::CaseInsensitive) == 0) {
            QString error;
            QSize sourceSize;
            if (!LibUnionImage_NameSpace::loadSvgImageFromFile(tempPath, image, error,
                                                                QSize(100, 100), 4096, &sourceSize)) {
                qCWarning(logImageViewer) << "Failed to render SVG thumbnail:" << tempPath << error;
            }
            if (size)
                *size = sourceSize;
        } else {
            QImageReader thumbReader(tempPath);
            thumbReader.setAutoTransform(true);
            const QSize orig = thumbReader.size();
            if (orig.isValid()) {
                if (size) {
                    *size = orig;
                }
                QSize thumbSize = orig;
                thumbSize.scale(100, 100, Qt::KeepAspectRatioByExpanding);
                thumbReader.setScaledSize(thumbSize);
                image = thumbReader.read();
            }
        }
        if (image.isNull()) {
            // 部分格式 QImageReader 不支持，回退全图加载
            image = readNormalImage(tempPath);
            if (size && image.isNull() == false) {
                *size = image.size();
            }
        }
    }
    // 缓存 100×100 缩略图（空图像不入缓存，避免污染后续有效请求）
    QImage tmpImage = image.scaled(100, 100, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
    if (!tmpImage.isNull()) {
        ThumbnailCache::instance()->add(tempPath, frameIndex, tmpImage);
    }

    if (size && size->isEmpty()) {
        *size = image.size();
    }
    // 调整图像大小
    if (!image.isNull() && image.size() != requestedSize && requestedSize.isValid()) {
        image = image.scaled(requestedSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        qCDebug(logImageViewer) << "Scaled thumbnail to:" << requestedSize;
    }
    qCDebug(logImageViewer) << "ThumbnailProvider::requestImage finished for id:" << id;
    return image;
}

/**
   @brief 调用 requestImage() 获取图形信息，返回格式为 QPixmap 。
 */
QPixmap ThumbnailProvider::requestPixmap(const QString &id, QSize *size, const QSize &requestedSize)
{
    qCDebug(logImageViewer) << "ThumbnailProvider::requestPixmap called for id:" << id << "requested size:" << requestedSize;
    return QPixmap::fromImage(requestImage(id, size, requestedSize));
}
