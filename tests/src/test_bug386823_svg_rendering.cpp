// SPDX-FileCopyrightText: 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// GTest 用例 — PMS 386823：看图软件无法展示部分 .SVG 格式的图片
// 修复 PR #474：引入 loadSvgImageFromFile() 使用 DTK DSvgRenderer 渲染 SVG，
// 绕过 Qt imageformats 中同格式插件的自动选择，修复 light-dark CSS 等导致部分 SVG 无法展示的问题。
//
// 测试覆盖范围：
// 1. loadSvgImageFromFile() — 合法/非法 SVG、requestedSize 缩放、maxDimension 钳制、sourceSize 输出、viewBox 回退
// 2. loadStaticImageFromFile() — SVG 路由到 DTK 渲染器
// 3. getImageType() — SVG 通过 DSvgRenderer 检测
// 4. ImageEditController::canEdit() — SVG 不在支持列表返回 false
// 5. renderSVG() — SVG 经 DTK 渲染器生成有效 pixmap

#include <gtest/gtest.h>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QPixmap>
#include <QSize>
#include <QString>
#include <QTemporaryDir>
#include <QUrl>

#include "unionimage.h"
#include "imageeditcontroller.h"
#include "stub_ext/stubext.h"

using namespace LibUnionImage_NameSpace;

namespace {

QString writeRawFile(const QTemporaryDir &dir, const QString &name, const QByteArray &data)
{
    const QString path = dir.filePath(name);
    QFile f(path);
    if (f.open(QIODevice::WriteOnly))
        f.write(data);
    f.close();
    return path;
}

QString writeSvgFile(const QTemporaryDir &dir, const QString &name,
                     int width, int height, const QString &fillColor = QStringLiteral("red"))
{
    const QString body = QString(
        "<svg xmlns='http://www.w3.org/2000/svg' width='%1' height='%2'>"
        "<rect width='%1' height='%2' fill='%3'/></svg>")
        .arg(width).arg(height).arg(fillColor);
    return writeRawFile(dir, name, body.toUtf8());
}

} // namespace

// ═══════════════════════════════════════════════════════════════
// loadSvgImageFromFile — DTK SVG 渲染器核心函数
// ═══════════════════════════════════════════════════════════════

class Bug386823SvgRenderingTest : public ::testing::Test {
protected:
    void SetUp() override { stub.clear(); }
    void TearDown() override { stub.clear(); }

    stub_ext::StubExt stub;
    QTemporaryDir tmpDir;
};

TEST_F(Bug386823SvgRenderingTest, LoadSvgImageFromFile_ValidSvg_ReturnsTrueWithImage)
{
    // Arrange
    const QString path = writeSvgFile(tmpDir, QStringLiteral("valid.svg"), 20, 10);

    // Act
    QImage image;
    QString error;
    const bool ok = loadSvgImageFromFile(path, image, error);

    // Assert
    EXPECT_TRUE(ok);
    EXPECT_FALSE(image.isNull());
    EXPECT_EQ(image.size(), QSize(20, 10));
    EXPECT_TRUE(error.isEmpty());
}

TEST_F(Bug386823SvgRenderingTest, LoadSvgImageFromFile_NonExistentFile_ReturnsFalseWithError)
{
    // Arrange
    const QString path = tmpDir.filePath(QStringLiteral("nonexistent.svg"));

    // Act
    QImage image;
    QString error;
    const bool ok = loadSvgImageFromFile(path, image, error);

    // Assert
    EXPECT_FALSE(ok);
    EXPECT_TRUE(image.isNull());
    EXPECT_FALSE(error.isEmpty());
    EXPECT_TRUE(error.contains(QStringLiteral("could not load")));
}

TEST_F(Bug386823SvgRenderingTest, LoadSvgImageFromFile_CorruptContent_ReturnsFalseWithError)
{
    // Arrange
    const QString path = writeRawFile(tmpDir, QStringLiteral("corrupt.svg"),
                                      QByteArrayLiteral("this is not valid SVG"));

    // Act
    QImage image;
    QString error;
    const bool ok = loadSvgImageFromFile(path, image, error);

    // Assert
    EXPECT_FALSE(ok);
    EXPECT_TRUE(image.isNull());
    EXPECT_FALSE(error.isEmpty());
}

TEST_F(Bug386823SvgRenderingTest, LoadSvgImageFromFile_WithRequestedSize_ScalesPreservingAspectRatio)
{
    // Arrange: original 200x100, request 50x50 → keep aspect ratio → 50x25
    const QString path = writeSvgFile(tmpDir, QStringLiteral("scaled.svg"), 200, 100);

    // Act
    QImage image;
    QString error;
    const bool ok = loadSvgImageFromFile(path, image, error, QSize(50, 50));

    // Assert
    EXPECT_TRUE(ok);
    EXPECT_FALSE(image.isNull());
    EXPECT_EQ(image.width(), 50);
    EXPECT_EQ(image.height(), 25);
    EXPECT_TRUE(error.isEmpty());
}

TEST_F(Bug386823SvgRenderingTest, LoadSvgImageFromFile_WithMaxDimension_ClampsOutputSize)
{
    // Arrange: original 8000x4000, no requestedSize, maxDimension=100 → clamped to 100x50
    const QString path = writeSvgFile(tmpDir, QStringLiteral("huge.svg"), 8000, 4000);

    // Act
    QImage image;
    QString error;
    const bool ok = loadSvgImageFromFile(path, image, error, QSize(), 100);

    // Assert
    EXPECT_TRUE(ok);
    EXPECT_FALSE(image.isNull());
    EXPECT_LE(image.width(), 100);
    EXPECT_LE(image.height(), 100);
    EXPECT_TRUE(error.isEmpty());
}

TEST_F(Bug386823SvgRenderingTest, LoadSvgImageFromFile_WithSourceSize_OutputContainsOriginalSize)
{
    // Arrange
    const QString path = writeSvgFile(tmpDir, QStringLiteral("sourcesize.svg"), 30, 15);

    // Act
    QImage image;
    QString error;
    QSize sourceSize;
    const bool ok = loadSvgImageFromFile(path, image, error, QSize(), 4096, &sourceSize);

    // Assert
    EXPECT_TRUE(ok);
    EXPECT_FALSE(image.isNull());
    EXPECT_EQ(sourceSize, QSize(30, 15));
    EXPECT_TRUE(error.isEmpty());
}

TEST_F(Bug386823SvgRenderingTest, LoadSvgImageFromFile_WithViewBoxOnly_UsesViewBoxForSize)
{
    // Arrange: SVG without width/height but with viewBox — fallback to viewBox size
    const QByteArray svg = QByteArrayLiteral(
        "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 40 20'>"
        "<rect width='40' height='20' fill='blue'/></svg>");
    const QString path = writeRawFile(tmpDir, QStringLiteral("viewbox.svg"), svg);

    // Act
    QImage image;
    QString error;
    const bool ok = loadSvgImageFromFile(path, image, error);

    // Assert
    EXPECT_TRUE(ok);
    EXPECT_FALSE(image.isNull());
    EXPECT_TRUE(error.isEmpty());
    EXPECT_EQ(image.size(), QSize(40, 20));
}

// ═══════════════════════════════════════════════════════════════
// loadStaticImageFromFile — SVG 路由到 DTK 渲染器
// ═══════════════════════════════════════════════════════════════

TEST_F(Bug386823SvgRenderingTest, LoadStaticImageFromFile_SvgFile_RoutesToDtkRenderer)
{
    // Arrange
    const QString path = writeSvgFile(tmpDir, QStringLiteral("static.svg"), 16, 8,
                                      QStringLiteral("#00ff00"));

    // Act
    QImage image;
    QString error;
    const bool ok = loadStaticImageFromFile(path, image, error);

    // Assert
    EXPECT_TRUE(ok);
    EXPECT_FALSE(image.isNull());
    EXPECT_EQ(image.size(), QSize(16, 8));
    EXPECT_TRUE(error.isEmpty());
}

TEST_F(Bug386823SvgRenderingTest, LoadStaticImageFromFile_CorruptSvg_ReturnsFalseWithError)
{
    // Arrange
    const QString path = writeRawFile(tmpDir, QStringLiteral("bad.svg"),
                                      QByteArrayLiteral("not svg"));

    // Act
    QImage image;
    QString error;
    const bool ok = loadStaticImageFromFile(path, image, error);

    // Assert
    EXPECT_FALSE(ok);
    EXPECT_TRUE(image.isNull());
    EXPECT_FALSE(error.isEmpty());
}

// ═══════════════════════════════════════════════════════════════
// getImageType — SVG 通过 DSvgRenderer 检测
// ═══════════════════════════════════════════════════════════════

TEST_F(Bug386823SvgRenderingTest, GetImageType_CorruptSvg_ReturnsNonSvgType)
{
    // Arrange: corrupt SVG content — DSvgRenderer should not validate it
    const QString path = writeRawFile(tmpDir, QStringLiteral("invalid.svg"),
                                      QByteArrayLiteral("garbage content"));

    // Act
    const auto type = getImageType(path);

    // Assert: corrupt SVG should not be detected as ImageTypeSvg
    EXPECT_NE(type, imageViewerSpace::ImageTypeSvg);
}

// ═══════════════════════════════════════════════════════════════
// ImageEditController::canEdit — SVG 不在编辑支持格式列表
// ═══════════════════════════════════════════════════════════════

TEST_F(Bug386823SvgRenderingTest, CanEdit_SvgFile_ReturnsFalseNotInSupportedFormats)
{
    // Arrange
    const QString path = writeSvgFile(tmpDir, QStringLiteral("editable.svg"), 10, 10);
    const QUrl source = QUrl::fromLocalFile(path);

    // Act
    ImageEditController controller;
    const bool editable = controller.canEdit(source);

    // Assert: SVG is not in the supported edit formats list (bmp, jpg, jpeg, png, ...)
    EXPECT_FALSE(editable);
}

// ═══════════════════════════════════════════════════════════════
// renderSVG (baseutils) — SVG 经 DTK 渲染器生成有效 pixmap
// ═══════════════════════════════════════════════════════════════

namespace Libutils {
namespace base {
QPixmap renderSVG(const QString &filePath, const QSize &size);
} // namespace base
} // namespace Libutils

TEST_F(Bug386823SvgRenderingTest, RenderSVG_ValidSvg_ReturnsNonNullPixmap)
{
    // Arrange
    const QString path = writeSvgFile(tmpDir, QStringLiteral("rendersvg.svg"), 32, 32);

    // Act
    const QPixmap pm = Libutils::base::renderSVG(path, QSize(16, 16));

    // Assert: valid SVG should produce a non-null pixmap via DTK renderer
    EXPECT_FALSE(pm.isNull());
}

TEST_F(Bug386823SvgRenderingTest, RenderSVG_CorruptSvg_ReturnsNullPixmap)
{
    // Arrange
    const QString path = writeRawFile(tmpDir, QStringLiteral("broken-render.svg"),
                                      QByteArrayLiteral("not valid svg at all"));

    // Act
    const QPixmap pm = Libutils::base::renderSVG(path, QSize(16, 16));

    // Assert: corrupt SVG should produce a null pixmap
    EXPECT_TRUE(pm.isNull());
}
