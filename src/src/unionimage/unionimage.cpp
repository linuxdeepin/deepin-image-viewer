// SPDX-FileCopyrightText: 2020-2026 UnionTech Software Technology Co., Ltd.
//
// SPDX-License-Identifier: GPL-3.0-or-later

#include "unionimage.h"

#include "exifreader.h"

#include <QObject>
#include <QMutex>
#include <QMutexLocker>
#include <QDateTime>
#include <QFile>
#include <QtMath>
#include <QMovie>
#include <QTransform>
#include <QPainter>
#include <QSvgGenerator>
#include <QImageReader>
#include <QMimeDatabase>
#include <QMimeType>
#include <DSvgRenderer>
#include <QDir>
#include <QDebug>
#include <QLoggingCategory>
#include <QtGlobal>
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QColorSpace>
#endif

#include "unionimage/imageutils.h"

#include <cstring>

#define SAVE_QUAITY_VALUE 100

Q_DECLARE_LOGGING_CATEGORY(logImageViewer)

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
/**
   @brief 转换图片颜色空间到sRGB，解决CMYK等颜色空间图片显示颜色不正确的问题
   @param image 原始图片
   @return 转换后的图片，如果不需要转换或转换失败则返回原图
   @note 此功能仅在Qt6中可用
 */
static QImage convertToSRgbColorSpace(const QImage &image)
{
    if (image.isNull()) {
        return image;
    }

    QColorSpace srgbColorSpace = QColorSpace::SRgb;
    
    bool needsConversion = false;
    if (image.colorSpace().isValid()) {
        qCDebug(logImageViewer) << "Image has color space:" << image.colorSpace().description();
        
        if (image.colorSpace() != srgbColorSpace) {
            needsConversion = true;
            qCDebug(logImageViewer) << "Converting color space from" << image.colorSpace().description() 
                     << "to sRGB";
        }
    } else {
        qCDebug(logImageViewer) << "Image has no valid color space, checking format for potential CMYK";
        if (image.format() == QImage::Format_CMYK8888) {
            needsConversion = true;
            qCDebug(logImageViewer) << "CMYK format detected, attempting conversion";
        }
    }
    
    if (!needsConversion) {
        qCDebug(logImageViewer) << "No color space conversion needed";
        return image;
    }

    QImage convertedImage = QImage();
    
    try {
        convertedImage = image.convertedToColorSpace(srgbColorSpace);
        if (!convertedImage.isNull()) {
            qCDebug(logImageViewer) << "Color space conversion method 1 (convertedToColorSpace) succeeded";
        } else {
            qCDebug(logImageViewer) << "Color space conversion method 1 failed";
        }
    } catch (...) {
        // Do not swallow the failure silently: the exception aborts method 1,
        // and if the fallbacks below fail too the original image is returned
        // (e.g. an unconverted CMYK image, cf. BUG326991).
        qCWarning(logImageViewer) << "Color space conversion method 1 threw exception,"
                                  << "format:" << image.format()
                                  << "colorSpace:" << image.colorSpace();
    }
    
    if (convertedImage.isNull()) {
        qCDebug(logImageViewer) << "Trying color space conversion method 2: manual color space setting";
        
        convertedImage = image.copy();
        convertedImage.setColorSpace(srgbColorSpace);
        
        if (convertedImage.format() != QImage::Format_RGB888 && 
            convertedImage.format() != QImage::Format_ARGB32 &&
            convertedImage.format() != QImage::Format_ARGB32_Premultiplied) {
            convertedImage = convertedImage.convertToFormat(QImage::Format_RGB888);
        }
        
        if (!convertedImage.isNull()) {
            qCDebug(logImageViewer) << "Color space conversion method 2 succeeded";
        }
    }
    
    if (convertedImage.isNull()) {
        qCDebug(logImageViewer) << "Trying color space conversion method 3: basic format conversion";
        convertedImage = image.convertToFormat(QImage::Format_RGB888);
        convertedImage.setColorSpace(srgbColorSpace);
        
        if (!convertedImage.isNull()) {
            qCDebug(logImageViewer) << "Color space conversion method 3 succeeded";
        }
    }
    
    if (convertedImage.isNull()) {
        qCWarning(logImageViewer) << "All color space conversion methods failed, returning original image";
        return image;
    }
    
    return convertedImage;
}
#endif
const QString DATETIME_FORMAT_NORMAL = "yyyy.MM.dd";

namespace LibUnionImage_NameSpace {

bool loadSvgImageFromFile(const QString &path, QImage &res, QString &errorMsg,
                          const QSize &requestedSize, int maxDimension, QSize *sourceSize)
{
    res = QImage();
    if (sourceSize)
        *sourceSize = QSize();

    Dtk::Gui::DSvgRenderer renderer(path);
    if (!renderer.isValid()) {
        res = QImage();
        errorMsg = QStringLiteral("DTK SVG renderer could not load: ") + path;
        return false;
    }

    QSize originalSize = renderer.defaultSize();
    if (!originalSize.isValid() || originalSize.isEmpty())
        originalSize = renderer.viewBoxF().size().toSize();
    if (!originalSize.isValid() || originalSize.isEmpty()) {
        res = QImage();
        errorMsg = QStringLiteral("SVG has no valid intrinsic size: ") + path;
        return false;
    }

    if (sourceSize)
        *sourceSize = originalSize;

    QSize renderSize = originalSize;
    if (requestedSize.isValid() && !requestedSize.isEmpty())
        renderSize.scale(requestedSize, Qt::KeepAspectRatio);
    if (maxDimension > 0 && (renderSize.width() > maxDimension || renderSize.height() > maxDimension))
        renderSize.scale(maxDimension, maxDimension, Qt::KeepAspectRatio);

    res = renderer.toImage(renderSize);
    if (res.isNull()) {
        errorMsg = QStringLiteral("DTK SVG renderer returned an empty image: ") + path;
        return false;
    }

    errorMsg.clear();
    return true;
}

class UnionImage_Private
{

public:
    UnionImage_Private()
    {
        qCDebug(logImageViewer) << "Initializing UnionImage_Private.";
        /*
         * 由于原设计方案采用多个key对应一个value的方案，在判断可读可写的过程中是通过value去找key因此造成了多种情况而在下方变量中未将key，写完整因此补全
         * */
        m_qtSupported << "BMP"
                      << "JPG"
                      << "JPEG"
                      << "JPS"
                      << "JPE"
                      << "PNG"
                      << "PBM"
                      << "PGM"
                      << "PPM"
                      << "PNM"
                      << "WBMP"
                      << "WEBP"
                      << "SVG"
                      << "ICNS"
                      << "GIF"
                      << "MNG"
                      << "TIF"
                      << "TIFF"
                      << "BMP"
                      << "XPM"
                      << "DNG"
                      << "RAF"
                      << "CR2"
                      << "MEF"
                      << "ORF"
                      << "ICO"
                      << "RAW"
                      << "MRW"
                      << "NEF"
                      << "JP2"
                      << "HEIF"
                      << "HEIC"
                      << "HEJ2"
                      << "AVIF"
                      << "TGA"
                      << "PSD"
                      << "PXM"
                      << "PIC"
                      << "PEF"
                      << "XBM"
                      << "ARW"
                      << "HDR"
                      << "J2K"
                      << "ICNS"
                      << "AVI"
                      << "VIFF"
                      << "IFF"
                      << "JP2"
                      << "WMF"
                      << "CRW"
                      << "X3F"
                      << "EPS"
                      << "SR2"
                      << "AVIFS";
        qCDebug(logImageViewer) << "Supported formats initialized. Count:" << m_qtSupported.size();
        m_canSave << "BMP"
                  << "JPG"
                  << "JPEG"
                  << "PNG"
                  << "PGM"
                  << "PPM"
                  << "XPM"
                  << "ICO"
                  << "ICNS";
        qCDebug(logImageViewer) << "Saveable formats initialized. Count:" << m_canSave.size();
        /*<< "PGM" << "PBM"*/
        m_qtrotate << "BMP"
                   << "JPG"
                   << "JPEG"
                   << "PNG"
                   << "PGM"
                   << "PPM"
                   << "XPM"
                   << "ICO"
                   << "ICNS";
        qCDebug(logImageViewer) << "Rotatable formats initialized. Count:" << m_qtrotate.size();
    }
    ~UnionImage_Private()
    {
        qCDebug(logImageViewer) << "UnionImage_Private destroyed.";
    }
    QStringList m_qtSupported;
    QStringList m_canSave;
    QStringList m_qtrotate;
};

static UnionImage_Private union_image_private;

/**
 * @brief noneQImage
 * @return QImage
 * 返回空图片
 */
UNIONIMAGESHARED_EXPORT QImage noneQImage()
{
    qCDebug(logImageViewer) << "Returning an empty QImage.";
    static QImage none(0, 0, QImage::Format_Invalid);
    return none;
}

UNIONIMAGESHARED_EXPORT const QStringList unionImageSupportFormat()
{
    qCDebug(logImageViewer) << "Getting supported image formats.";
    static QStringList res;
    if (res.empty()) {
        qCDebug(logImageViewer) << "Result list is empty, populating from m_qtSupported.";
        QStringList list = union_image_private.m_qtSupported;
        res.append(list);
    }
    qCDebug(logImageViewer) << "Returning" << res.size() << "supported formats.";
    return res;
}

UNIONIMAGESHARED_EXPORT const QStringList supportStaticFormat()
{
    qCDebug(logImageViewer) << "Getting supported static image formats.";
    return (union_image_private.m_qtSupported);
}

/**
 * @brief size2Human
 * @param bytes
 * @author LMH
 * @return QString
 * 照片尺寸转化为QString格式
 */
UNIONIMAGESHARED_EXPORT QString size2Human(const qlonglong bytes)
{
    qCDebug(logImageViewer) << "Converting bytes to human readable size:" << bytes;
    qlonglong kb = 1024;
    if (bytes < kb) {
        qCDebug(logImageViewer) << "Size less than KB, returning in Bytes.";
        return QString::number(bytes) + " B";
    } else if (bytes < kb * kb) {
        qCDebug(logImageViewer) << "Size less than MB, returning in KB.";
        QString vs = QString::number(static_cast<double>(bytes) / kb, 'f', 1);
        if (qCeil(vs.toDouble()) == qFloor(vs.toDouble())) {
            qCDebug(logImageViewer) << "KB value is integer.";
            return QString::number(static_cast<int>(vs.toDouble())) + " KB";
        } else {
            qCDebug(logImageViewer) << "KB value has decimal.";
            return vs + " KB";
        }
    } else if (bytes < kb * kb * kb) {
        qCDebug(logImageViewer) << "Size less than GB, returning in MB.";
        QString vs = QString::number(static_cast<double>(bytes) / kb / kb, 'f', 1);
        if (qCeil(vs.toDouble()) == qFloor(vs.toDouble())) {
            qCDebug(logImageViewer) << "MB value is integer.";
            return QString::number(static_cast<int>(vs.toDouble())) + " MB";
        } else {
            qCDebug(logImageViewer) << "MB value has decimal.";
            return vs + " MB";
        }
    } else {
        // 修改了当超过一个G的图片,应该用G返回,不应该返回一堆数字,bug68094
        qCDebug(logImageViewer) << "Size is 1GB or more, returning in GB.";
        QString vs = QString::number(static_cast<double>(bytes) / kb / kb / kb, 'f', 1);
        if (qCeil(vs.toDouble()) == qFloor(vs.toDouble())) {
            qCDebug(logImageViewer) << "GB value is integer.";
            return QString::number(static_cast<int>(vs.toDouble())) + " GB";
        } else {
            qCDebug(logImageViewer) << "GB value has decimal.";
            return vs + " GB";
        }
    }
}

/**
 * @brief getFileFormat
 * @param path
 * @author LMH
 * @return QString
 * 文件路径获取文件后缀名
 */
UNIONIMAGESHARED_EXPORT const QString getFileFormat(const QString &path)
{
    qCDebug(logImageViewer) << "Getting file format for path:" << path;
    QFileInfo fi(path);
    QString suffix = fi.suffix();
    qCDebug(logImageViewer) << "File suffix:" << suffix;
    return suffix;
}

UNIONIMAGESHARED_EXPORT const QString getFileMimeType(const QString &path)
{
    qCDebug(logImageViewer) << "Getting file MIME type for path:" << path;
    QMimeDatabase mimeDB;
    QMimeType mimeType = mimeDB.mimeTypeForFile(path);
    QString mimeTypeName = mimeType.name();
    qCDebug(logImageViewer) << "Detected MIME type name:" << mimeTypeName;

    static QMap<QString, QString> mimeToFormat;
    if (mimeToFormat.isEmpty()) {
        qCDebug(logImageViewer) << "MIME to format map is empty, initializing.";
        mimeToFormat["image/jpeg"] = "JPEG";
        mimeToFormat["image/pjpeg"] = "JPEG";
        mimeToFormat["image/jpg"] = "JPG";
        mimeToFormat["image/x-jps"] = "JPS";
        mimeToFormat["image/x-jpe"] = "JPE";
        mimeToFormat["image/png"] = "PNG";
        mimeToFormat["image/x-portable-bitmap"] = "PBM";
        mimeToFormat["image/x-portable-graymap"] = "PGM";
        mimeToFormat["image/x-portable-pixmap"] = "PPM";
        mimeToFormat["image/x-portable-anymap"] = "PNM";
        mimeToFormat["image/vnd.wap.wbmp"] = "WBMP";
        mimeToFormat["image/webp"] = "WEBP";
        mimeToFormat["image/svg+xml"] = "SVG";
        mimeToFormat["application/x-icns"] = "ICNS";
        mimeToFormat["image/x-icns"] = "ICNS";
        mimeToFormat["image/gif"] = "GIF";
        mimeToFormat["video/x-mng"] = "MNG";
        mimeToFormat["image/tif"] = "TIF";
        mimeToFormat["image/tiff"] = "TIFF";
        mimeToFormat["image/bmp"] = "BMP";
        mimeToFormat["image/x-ms-bmp"] = "BMP";
        mimeToFormat["image/x-xpixmap"] = "XPM";
        mimeToFormat["image/x-adobe-dng"] = "DNG";
        mimeToFormat["image/x-fuji-raf"] = "RAF";
        mimeToFormat["image/x-canon-cr2"] = "CR2";
        mimeToFormat["image/x-mef"] = "MEF";
        mimeToFormat["image/x-olympus-orf"] = "ORF";
        mimeToFormat["image/x-icon"] = "ICO";
        mimeToFormat["image/vnd.microsoft.icon"] = "ICO";
        mimeToFormat["image/x-raw"] = "RAW";
        mimeToFormat["image/x-minolta-mrw"] = "MRW";
        mimeToFormat["image/x-nikon-nef"] = "NEF";
        mimeToFormat["image/jp2"] = "JP2";
        mimeToFormat["image/jpx"] = "JP2";
        mimeToFormat["image/jpm"] = "JP2";
        mimeToFormat["image/heif"] = "HEIF";
        mimeToFormat["image/heic"] = "HEIC";
        mimeToFormat["image/hej2"] = "HEJ2";
        mimeToFormat["image/avif"] = "AVIF";
        mimeToFormat["image/avifs"] = "AVIFS";
        mimeToFormat["image/x-tga"] = "TGA";
        mimeToFormat["image/vnd.adobe.photoshop"] = "PSD";
        mimeToFormat["image/x-pxm"] = "PXM";
        mimeToFormat["image/x-pic"] = "PIC";
        mimeToFormat["image/x-pentax-pef"] = "PEF";
        mimeToFormat["image/x-xbitmap"] = "XBM";
        mimeToFormat["image/x-sony-arw"] = "ARW";
        mimeToFormat["image/x-hdr"] = "HDR";
        mimeToFormat["image/x-j2k"] = "J2K";
        mimeToFormat["image/avi"] = "AVI";
        mimeToFormat["video/avi"] = "AVI";
        mimeToFormat["image/x-viff"] = "VIFF";
        mimeToFormat["image/x-ilbm"] = "IFF";
        mimeToFormat["image/x-windows-metafile"] = "WMF";
        mimeToFormat["application/x-msmetafile"] = "WMF";
        mimeToFormat["image/x-wmf"] = "WMF";
        mimeToFormat["image/x-canon-crw"] = "CRW";
        mimeToFormat["image/x-sigma-x3f"] = "X3F";
        mimeToFormat["image/x-eps"] = "EPS";
        mimeToFormat["image/x-sony-sr2"] = "SR2";
    }

    if (mimeToFormat.contains(mimeTypeName)) {
        QString format = mimeToFormat[mimeTypeName];
        qCDebug(logImageViewer) << "Mapped MIME type to format:" << format;
        return format;
    }

    qCDebug(logImageViewer) << "MIME type not found in map, returning original MIME type name:" << mimeTypeName;
    return QString();
}

UNIONIMAGESHARED_EXPORT bool canSave(const QString &path)
{
    qCDebug(logImageViewer) << "Checking if image can be saved for path:" << path;
    QImageReader r(path);
    if (r.imageCount() > 1) {
        qCDebug(logImageViewer) << "Image has multiple frames, cannot be saved directly.";
        return false;
    }
    QFileInfo info(path);
    if (union_image_private.m_canSave.contains(info.suffix().toUpper())) {
        qCDebug(logImageViewer) << "Image format " << info.suffix().toUpper() << " is in supported save list.";
        return true;
    }
    qCDebug(logImageViewer) << "Image format " << info.suffix().toUpper() << " is not in supported save list.";
    return false;
}

UNIONIMAGESHARED_EXPORT QString unionImageVersion()
{
    qCDebug(logImageViewer) << "Retrieving UnionImage version.";
    QString ver;
    ver.append("UnionImage Version:");
    ver.append("0.0.4");
    ver.append("\n");
    qCDebug(logImageViewer) << "UnionImage version:" << ver;
    return ver;
}

UNIONIMAGESHARED_EXPORT bool loadStaticImageFromFile(const QString &path, QImage &res, QString &errorMsg, const QString &format_bar, int maxDimension)
{
    qCDebug(logImageViewer) << "Loading static image from file:" << path;
    QFileInfo file_info(path);
    if (file_info.size() == 0) {
        qCWarning(logImageViewer) << "Empty file:" << path;
        res = QImage();
        errorMsg = "error file!";
        return false;
    }
    QString file_suffix_upper = getFileFormat(path).toUpper();
    QString file_mimeType = getFileMimeType(path).toUpper();
    qCDebug(logImageViewer) << "Detected file suffix:" << file_suffix_upper << ", MIME type:" << file_mimeType;

    QByteArray temp_path;
    temp_path.append(path.toUtf8());
    QString file_suffix_lower = file_suffix_upper.toLower();

    // SVG must use the same DTK/librsvg implementation as the dedicated Qt image plugin.
    // Do not let QImageReader choose libqsvg.so when both SVG plugins are installed.
    if (file_suffix_upper == QStringLiteral("SVG"))
        return loadSvgImageFromFile(path, res, errorMsg, QSize(), maxDimension);

    if (union_image_private.m_qtSupported.contains(file_suffix_upper) || union_image_private.m_qtSupported.contains(file_mimeType)) {
        qCDebug(logImageViewer) << "File format or MIME type is supported by Qt.";
        QImageReader reader;
        QImage res_qt;
        reader.setFileName(path);
        if (format_bar.isEmpty()) {
            qCDebug(logImageViewer) << "Format bar is empty, setting format to detected suffix:" << file_suffix_lower;
            reader.setFormat(file_suffix_lower.toLatin1());
        } else {
            qCDebug(logImageViewer) << "Format bar is not empty, setting format to:" << format_bar;
            reader.setFormat(format_bar.toLatin1());
        }
        reader.setAutoTransform(true);
        
        // 增加内存限制，支持加载大图片
        reader.setAllocationLimit(2048);
        qCDebug(logImageViewer) << "Set QImageReader allocation limit to 2048MB";
        
        QSize originalSize = reader.size();
        if (originalSize.width() > maxDimension || originalSize.height() > maxDimension) {
            qCDebug(logImageViewer) << "Large image detected (" << originalSize.width() << "x" << originalSize.height()
                                  << "), scaling down to max dimension:" << maxDimension;
            
            QSize scaledSize = originalSize;
            scaledSize.scale(maxDimension, maxDimension, Qt::KeepAspectRatio);
            reader.setScaledSize(scaledSize);
            qCDebug(logImageViewer) << "Image scaled to:" << scaledSize;
        }
        
        if (reader.imageCount() > 0 || file_suffix_upper != "ICNS") {
            qCDebug(logImageViewer) << "Image has frames or is not ICNS, attempting to read.";
            res_qt = reader.read();
            if (res_qt.isNull()) {
                qCDebug(logImageViewer) << "Failed to read image with QImageReader, trying old method";
                // try old loading method
                QString format = detectImageFormat(path);
                QImageReader readerF(path, format.toLatin1());
                QImage try_res;
                readerF.setAutoTransform(true);
                if (readerF.canRead()) {
                    try_res = readerF.read();
                    qCDebug(logImageViewer) << "Successfully read image with old method.";
                } else {
                    errorMsg = "can't read image:" + readerF.errorString() + format;
                    qCWarning(logImageViewer) << errorMsg;
                    try_res = QImage(path);
                    qCDebug(logImageViewer) << "Failed to read image with old method, falling back to QImage constructor.";
                }
                if (try_res.isNull()) {
                    errorMsg = "load image by qt faild, use format:" + reader.format() + " ,path:" + path;
                    qCWarning(logImageViewer) << errorMsg;
                    res = QImage();
                    return false;
                }
                errorMsg = "use old method to load QImage";
                qCDebug(logImageViewer) << "Successfully loaded image using old method";
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
                // 应用颜色空间转换，解决CMYK等格式的颜色显示问题 (仅Qt6)
                res = convertToSRgbColorSpace(try_res);
#else
                res = try_res;
#endif
                return true;
            }
            errorMsg = "use QImage";
            qCDebug(logImageViewer) << "Successfully loaded image using QImageReader";
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
            // 应用颜色空间转换，解决CMYK等格式的颜色显示问题 (仅Qt6)
            res = convertToSRgbColorSpace(res_qt);
#else
            res = res_qt;
#endif
        } else {
            qCWarning(logImageViewer) << "No images found in file:" << path;
            res = QImage();
            return false;
        }
        return true;
    }
    qCWarning(logImageViewer) << "Unsupported image format:" << file_suffix_upper;
    return false;
}

UNIONIMAGESHARED_EXPORT QString detectImageFormat(const QString &path)
{
    qCDebug(logImageViewer) << "Detecting image format for:" << path;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        qCWarning(logImageViewer) << "Failed to open file for format detection:" << path;
        return "";
    }

    const QByteArray data = file.read(1024);
    file.close();
    qCDebug(logImageViewer) << "Read" << data.size() << "bytes for format detection.";

    // Check bmp file.
    if (data.startsWith("BM")) {
        qCDebug(logImageViewer) << "Detected BMP format";
        return "BMP";
    }

    // Check dds file.
    if (data.startsWith("DDS")) {
        qCDebug(logImageViewer) << "Detected DDS format";
        return "DDS";
    }

    // Check gif file.
    if (data.startsWith("GIF8")) {
        qCDebug(logImageViewer) << "Detected GIF format";
        return "GIF";
    }

    // Check Max OS icons file.
    if (data.startsWith("icns")) {
        qCDebug(logImageViewer) << "Detected ICNS format";
        return "ICNS";
    }

    // Check jpeg file.
    if (data.startsWith("\xff\xd8")) {
        qCDebug(logImageViewer) << "Detected JPG format";
        return "JPG";
    }

    // Check mng file.
    if (data.startsWith("\x8a\x4d\x4e\x47\x0d\x0a\x1a\x0a")) {
        qCDebug(logImageViewer) << "Detected MNG format";
        return "MNG";
    }

    // Check net pbm file (BitMap).
    if (data.startsWith("P1") || data.startsWith("P4")) {
        qCDebug(logImageViewer) << "Detected PBM format";
        return "PBM";
    }

    // Check pgm file (GrayMap).
    if (data.startsWith("P2") || data.startsWith("P5")) {
        qCDebug(logImageViewer) << "Detected PGM format";
        return "PGM";
    }

    // Check ppm file (PixMap).
    if (data.startsWith("P3") || data.startsWith("P6")) {
        qCDebug(logImageViewer) << "Detected PPM format";
        return "PPM";
    }

    // Check png file.
    if (data.startsWith("\x89PNG\x0d\x0a\x1a\x0a")) {
        qCDebug(logImageViewer) << "Detected PNG format";
        return "PNG";
    }

    // Check svg file.
    if (data.indexOf("<svg") > -1) {
        qCDebug(logImageViewer) << "Detected SVG format";
        return "SVG";
    }

    // TODO(xushaohua): tga file is not supported yet.

    // Check tiff file.
    if (data.startsWith("MM\x00\x2a") || data.startsWith("II\x2a\x00")) {
        qCDebug(logImageViewer) << "Detected TIFF format";
        return "TIFF";
    }

    // TODO(xushaohua): Support wbmp file.

    // Check webp file.
    if (data.startsWith("RIFFr\x00\x00\x00WEBPVP")) {
        qCDebug(logImageViewer) << "Detected WEBP format";
        return "WEBP";
    }

    // Check xbm file.
    if (data.indexOf("#define max_width ") > -1 && data.indexOf("#define max_height ") > -1) {
        qCDebug(logImageViewer) << "Detected XBM format";
        return "XBM";
    }

    // Check xpm file.
    if (data.startsWith("/* XPM */")) {
        qCDebug(logImageViewer) << "Detected XPM format";
        return "XPM";
    }

    QFileInfo info(path);
    QString suffix = info.suffix().toUpper();
    qCDebug(logImageViewer) << "Using file extension as format:" << suffix;
    return suffix;
}

UNIONIMAGESHARED_EXPORT bool isNoneQImage(const QImage &qi)
{
    qCDebug(logImageViewer) << "Checking if QImage is null or invalid.";
    return (qi == noneQImage());
}

UNIONIMAGESHARED_EXPORT bool rotateImage(int angel, QImage &image)
{
    qCDebug(logImageViewer) << "Rotating image by" << angel << "degrees";
    if (angel % 90 != 0) {
        qCWarning(logImageViewer) << "Unsupported rotation angle:" << angel;
        return false;
    }
    if (image.isNull()) {
        qCWarning(logImageViewer) << "Cannot rotate null image";
        return false;
    }
    QImage image_copy(image);
    if (!image_copy.isNull()) {
        QTransform rotatematrix;
        rotatematrix.rotate(angel);
        image = image_copy.transformed(rotatematrix, Qt::SmoothTransformation);
        qCDebug(logImageViewer) << "Successfully rotated image to" << angel << "degrees";
        return true;
    }
    qCWarning(logImageViewer) << "Failed to create image copy for rotation";
    return false;
}

/**
 * @brief 根据翻转、旋转类型 \a orientation 对传入的图片 \a image 进行翻转旋转操作。
 * @param image         传入图片
 * @param orientation   翻转、旋转类型
 * @return 翻转、旋转后的图片
 */
QImage adjustImageToRealPosition(const QImage &image, int orientation)
{
    qCDebug(logImageViewer) << "Adjusting image to real position based on orientation:" << orientation;
    QImage result = image;

    switch (orientation) {
    case 1:   // 不做操作
    default:
        break;
    case 2:   // 水平翻转
        result = result.mirrored(true, false);
        break;
    case 3:   // 180度翻转
        rotateImage(180, result);
        break;
    case 4:   // 垂直翻转
        result = result.mirrored(false, true);
        break;
    case 5:   // 顺时针90度+水平翻转
        rotateImage(90, result);
        result = result.mirrored(true, false);
        break;
    case 6:   // 顺时针90度
        rotateImage(90, result);
        break;
    case 7:   // 顺时针90度+垂直翻转
        rotateImage(90, result);
        result = result.mirrored(false, true);
        break;
    case 8:   // 逆时针90度
        rotateImage(-90, result);
        break;
    };

    return result;
}

UNIONIMAGESHARED_EXPORT bool rotateImageFile(int angel, const QString &path, QString &erroMsg, const QString &targetPath)
{
    qCDebug(logImageViewer) << "Rotating image file:" << path << "by" << angel << "degrees";
    if (angel % 90 != 0) {
        erroMsg = "unsupported angel";
        qCWarning(logImageViewer) << erroMsg;
        return false;
    }

    // 保存文件路径，若未设置则保存至原文件
    QString savePath = targetPath.isEmpty() ? path : targetPath;

    QString format = detectImageFormat(path);
    if (format == "SVG") {
        qCDebug(logImageViewer) << "Rotating SVG file";
        QImage image_copy;
        if (!loadStaticImageFromFile(path, image_copy, erroMsg)) {
            erroMsg = "rotate load QImage faild, path:" + path + "  ,format:+" + format;
            qCWarning(logImageViewer) << erroMsg;
            return false;
        }
        QSvgGenerator generator;
        generator.setFileName(savePath);
        generator.setViewBox(QRect(0, 0, image_copy.width(), image_copy.height()));
        QPainter rotatePainter;
        rotatePainter.begin(&generator);
        rotatePainter.resetTransform();
        rotatePainter.setRenderHint(QPainter::Antialiasing, true);
        int realangel = angel / 90;
        if (realangel > 0) {
            for (int i = 0; i < qAbs(realangel); i++) {
                rotatePainter.translate(image_copy.width(), 0);
                rotatePainter.rotate(90 * (realangel / qAbs(realangel)));
            }
        } else {
            for (int i = 0; i < qAbs(realangel); i++) {
                rotatePainter.translate(0, image_copy.height());
                rotatePainter.rotate(90 * (realangel / qAbs(realangel)));
            }
        }
        rotatePainter.drawImage(image_copy.rect(), image_copy.scaled(image_copy.width(), image_copy.height()));
        rotatePainter.resetTransform();
        generator.setSize(QSize(image_copy.width(), image_copy.height()));
        rotatePainter.end();
        qCDebug(logImageViewer) << "Successfully rotated SVG file";
        return true;

    } else if (union_image_private.m_qtrotate.contains(format)) {
        // 由于Qt内部不会去读图片的EXIF信息来判断当前的图像矩阵的真实位置，同时回写数据的时候会丢失全部的EXIF数据
        int orientation = getOrientation(path);
        QImage image_copy(path);
        image_copy = adjustImageToRealPosition(image_copy, orientation);
        if (!image_copy.isNull()) {
            QTransform rotatematrix;
            rotatematrix.rotate(angel);
            image_copy = image_copy.transformed(rotatematrix, Qt::SmoothTransformation);
            if (image_copy.save(savePath, format.toLatin1().data(), SAVE_QUAITY_VALUE)) {
                qCDebug(logImageViewer) << "Successfully rotated and saved image";
                return true;
            } else {
                erroMsg = "save image failed";
                qCWarning(logImageViewer) << erroMsg;
                return false;
            }
        }
        erroMsg = "rotate by qt failed";
        qCWarning(logImageViewer) << erroMsg;
        return false;
    }

    erroMsg = "not support rotate image format: " + format;
    qCWarning(logImageViewer) << erroMsg;
    return false;
}

UNIONIMAGESHARED_EXPORT bool rotateImageFIleWithImage(int angel, QImage &img, const QString &path, QString &erroMsg)
{
    if (angel % 90 != 0) {
        erroMsg = "unsupported angle";
        return false;
    }
    QImage image_copy;
    if (img.isNull()) {
        erroMsg = "image is null";
        return false;
    } else
        image_copy = img;

    QString format = detectImageFormat(path);
    if (format == "SVG") {
        QSvgGenerator generator;
        generator.setFileName(path);
        generator.setViewBox(QRect(0, 0, image_copy.width(), image_copy.height()));
        QPainter rotatePainter;
        rotatePainter.begin(&generator);
        rotatePainter.resetTransform();
        rotatePainter.setRenderHint(QPainter::Antialiasing, true);
        int realangel = angel / 90;
        if (realangel > 0) {
            for (int i = 0; i < qAbs(realangel); i++) {
                rotatePainter.translate(image_copy.width(), 0);
                rotatePainter.rotate(90 * (realangel / qAbs(realangel)));
            }
        } else {
            for (int i = 0; i < qAbs(realangel); i++) {
                rotatePainter.translate(0, image_copy.height());
                rotatePainter.rotate(90 * (realangel / qAbs(realangel)));
            }
        }
        rotatePainter.drawImage(image_copy.rect(), image_copy.scaled(image_copy.width(), image_copy.height()));
        rotatePainter.resetTransform();
        generator.setSize(QSize(image_copy.width(), image_copy.height()));
        rotatePainter.end();
        return true;
    } else if (format == "JPG" || format == "JPEG") {
        QImage image_copy(path, "JPG");
        if (!image_copy.isNull()) {
            QPainter rotatePainter(&image_copy);
            rotatePainter.rotate(angel);
            rotatePainter.end();
            image_copy.save(path, "jpg", SAVE_QUAITY_VALUE);
            return true;
        }
    }
    return false;
}

UNIONIMAGESHARED_EXPORT QMap<QString, QString> getAllMetaData(const QString &path)
{
    qCDebug(logImageViewer) << "Getting metadata for:" << path;
    QMap<QString, QString> admMap;
    QFileInfo info(path);
    admMap.insert("DateTimeDigitized", info.lastModified().toString("yyyy/MM/dd HH:mm"));

    // The value of width and height might incorrect
    QImageReader reader(path);
    
    // 增加内存限制，支持读取大图片的元数据
    reader.setAllocationLimit(2048);
    qCDebug(logImageViewer) << "Set QImageReader allocation limit to 2048MB for metadata reading";
    
    QSize originalSize = reader.size();
    readExifMetadata(path, reader.format(), admMap);

    if (!admMap.contains("DateTimeOriginal"))
        admMap.insert("DateTimeOriginal", info.lastModified().toString("yyyy/MM/dd HH:mm"));

    const int maxDimension = 4096;
    int w = originalSize.width();
    int h = originalSize.height();
    
    if (originalSize.width() > maxDimension || originalSize.height() > maxDimension) {
        qCDebug(logImageViewer) << "Large image detected for metadata reading (" << originalSize.width() << "x" << originalSize.height()
                              << "), scaling down to max dimension:" << maxDimension;
        
        QSize scaledSize = originalSize;
        scaledSize.scale(maxDimension, maxDimension, Qt::KeepAspectRatio);
        
        admMap.insert("OriginalDimension", QString::number(w) + "x" + QString::number(h));
        admMap.insert("OriginalWidth", QString::number(w));
        admMap.insert("OriginalHeight", QString::number(h));
        
        w = scaledSize.width();
        h = scaledSize.height();
        
        qCDebug(logImageViewer) << "Image scaled for metadata to:" << scaledSize;
    }
    
    admMap.insert("Dimension", QString::number(w) + "x" + QString::number(h));
    // 记录图片宽高
    admMap.insert("Width", QString::number(w));
    admMap.insert("Height", QString::number(h));

    admMap.insert("FileName", info.fileName());
    // 应该使用qfileinfo的格式
    admMap.insert("FileFormat", getFileFormat(path));
    admMap.insert("FileSize", size2Human(info.size()));
    admMap.insert("FileMimeType", getFileMimeType(path));
    return admMap;
}

UNIONIMAGESHARED_EXPORT bool isImageSupportRotate(const QString &path)
{
    return canSave(path);
}

UNIONIMAGESHARED_EXPORT int getOrientation(const QString &path)
{
    return getExifOrientation(path);
}

UNIONIMAGESHARED_EXPORT bool creatNewImage(QImage &res, int width, int height, int depth, SupportType type)
{
    Q_UNUSED(type);
    if (depth == 8) {
        res = QImage(width, height, QImage::Format_RGB888);
    } else if (depth == 16) {
        res = QImage(width, height, QImage::Format_RGB16);
    } else {
        res = QImage(width, height, QImage::Format_RGB32);
    }
    return true;
}

imageViewerSpace::ImageType getImageType(const QString &imagepath)
{
    qCDebug(logImageViewer) << "Getting image type for:" << imagepath;
    imageViewerSpace::ImageType type = imageViewerSpace::ImageType::ImageTypeBlank;
    // 新增获取图片是属于静态图还是动态图还是多页图
    if (!imagepath.isEmpty()) {
        QFileInfo fi(imagepath);
        if (!fi.exists()) {
            // 文件不存在返回空
            qCWarning(logImageViewer) << "File does not exist:" << imagepath;
            return imageViewerSpace::ImageTypeBlank;
        }

        QString strType = fi.suffix().toLower();
        // 解决bug57394 【专业版1031】【看图】【5.6.3.74】【修改引入】pic格式图片变为翻页状态，不为动图且首张显示序号为0
        QMimeDatabase db;
        QMimeType mt = db.mimeTypeForFile(imagepath, QMimeDatabase::MatchContent);
        QMimeType mt1 = db.mimeTypeForFile(imagepath, QMimeDatabase::MatchExtension);
        QString path1 = mt.name();
        QString path2 = mt1.name();

        if (strType == "svg") {
            Dtk::Gui::DSvgRenderer renderer(imagepath);
            if (renderer.isValid()) {
                qCDebug(logImageViewer) << "Detected SVG image type with DTK renderer";
                return imageViewerSpace::ImageTypeSvg;
            }
        }

        QImageReader imgreader(imagepath);
        int nSize = imgreader.imageCount();
        if ((strType == "mng")
                   || ((strType == "gif") && nSize > 1)
                   || (strType == "webp" && nSize > 1)
                   || ((mt.name().startsWith("image/gif")) && nSize > 1)
                   || ((mt1.name().startsWith("image/gif")) && nSize > 1)
                   || ((mt.name().startsWith("video/x-mng")))
                   || ((mt1.name().startsWith("video/x-mng")))) {
            qCDebug(logImageViewer) << "Detected dynamic image type with" << nSize << "frames";
            type = imageViewerSpace::ImageTypeDynamic;
        } else if (nSize > 1) {
            qCDebug(logImageViewer) << "Detected multi-page image type with" << nSize << "pages";
            type = imageViewerSpace::ImageTypeMulti;
        } else {
            qCDebug(logImageViewer) << "Detected static image type";
            type = imageViewerSpace::ImageTypeStatic;
        }
    }
    return type;
}

imageViewerSpace::PathType getPathType(const QString &imagepath)
{
    qCDebug(logImageViewer) << "Getting path type for:" << imagepath;
    // 判断文件路径来自于哪里
    imageViewerSpace::PathType type = imageViewerSpace::PathType::PathTypeLOCAL;
    if (imagepath.indexOf("smb-share:server=") != -1) {
        qCDebug(logImageViewer) << "Detected SMB path type";
        type = imageViewerSpace::PathTypeSMB;
    } else if (imagepath.indexOf("mtp:host=") != -1) {
        qCDebug(logImageViewer) << "Detected MTP path type";
        type = imageViewerSpace::PathTypeMTP;
    } else if (imagepath.indexOf("gphoto2:host=Apple") != -1) {
        qCDebug(logImageViewer) << "Detected Apple path type";
        type = imageViewerSpace::PathTypeAPPLE;
    } else if (imagepath.indexOf("gphoto2:host=") != -1) {
        qCDebug(logImageViewer) << "Detected PTP path type";
        type = imageViewerSpace::PathTypePTP;
    } else if (Libutils::image::isVaultFile(imagepath)) {
        qCDebug(logImageViewer) << "Detected safebox path type";
        type = imageViewerSpace::PathTypeSAFEBOX;
    } else if (imagepath.contains(QDir::homePath() + "/.local/share/Trash")) {
        qCDebug(logImageViewer) << "Detected recycle bin path type";
        type = imageViewerSpace::PathTypeRECYCLEBIN;
    }
    // todo
    return type;
}

};
