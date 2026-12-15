// SPDX-FileCopyrightText: 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: GPL-3.0-or-later

// 测试对象：qimage-plugins/libraw/main.cpp 中 FreeimageQt5Plugin::capabilities()
// 覆盖提交 4b76503e 新增的 null device 处理分支及原有 content sniffing 分支。
//
// 分支清单（来源：main.cpp FreeimageQt5Plugin::capabilities）
// A1: isRaw=true → 进入 if 块
// A2: isRaw=false, format=="tif" → 进入 if 块
// A3: isRaw=false, format=="tiff" → 进入 if 块
// A4: isRaw=false, format 非 RAW/tif/tiff → 跳过 if 块
// B1: device==nullptr → null device 分支（4b76503e 新增）
//   C1: isRaw=true → CanRead（4b76503e 新增）
//   C2: isRaw=false(tif/tiff) → 不返回 CanRead（4b76503e 新增）
// B2: device!=nullptr → content sniffing 分支
//   D1: device->isReadable()=true && canRead=true → CanRead
//   D2: device->isReadable()=true && canRead=false → 无
//   D3: device->isReadable()=false → 短路，无
//
// 用例映射：
// - NullDevice_RawFormat_ReturnsCanRead                        → A1,B1,C1
// - NullDevice_LowerCaseRawFormat_ReturnsCanRead               → A1,B1,C1
// - NullDevice_AllRawKeys_ReturnCanRead (TEST_P)               → A1,B1,C1
// - NullDevice_TifFormat_ReturnsNoCapability                   → A2,B1,C2
// - NullDevice_TiffFormat_ReturnsNoCapability                  → A3,B1,C2
// - NullDevice_NonRawNonTiffFormat_ReturnsNoCapability         → A4
// - NullDevice_EmptyFormat_ReturnsNoCapability                 → A4
// - Device_Readable_CanReadStubbedTrue_RawFormat_ReturnsCanRead  → A1,B2,D1
// - Device_Readable_CanReadStubbedTrue_TifFormat_ReturnsCanRead → A2,B2,D1
// - Device_Readable_CanReadStubbedFalse_RawFormat_ReturnsNone   → A1,B2,D2
// - Device_NotReadable_RawFormat_ReturnsNoCapability           → A1,B2,D3
// - Device_Readable_CanReadStubbedTrue_NonRawFormat_ReturnsNone → A4

#include <gtest/gtest.h>

#include <QBuffer>
#include <QByteArray>
#include <QImageIOPlugin>
#include <QIODevice>
#include <QStringList>

#include "stub_ext/stubext.h"
#include "rawiohandler.h"

// FreeimageQt5Plugin 在 main.cpp 中定义（含 Q_OBJECT / Q_PLUGIN_METADATA），
// 编译时 main.cpp 作为独立翻译单元加入测试目标（AUTOMOC 处理 Q_OBJECT），
// 此声明仅暴露公共接口供测试调用；vtable 由 main.cpp 翻译单元提供。
class FreeimageQt5Plugin : public QImageIOPlugin
{
public:
    QStringList keys() const;
    Capabilities capabilities(QIODevice *device,
                              const QByteArray &format) const override;
    QImageIOHandler *create(QIODevice *device,
                            const QByteArray &format = QByteArray()) const override;
};

class FreeimageQt5PluginCapabilitiesTest : public ::testing::Test
{
protected:
    FreeimageQt5Plugin plugin;
};

// ---------------------------------------------------------------------------
// null device 分支（4b76503e 新增）
// ---------------------------------------------------------------------------

TEST_F(FreeimageQt5PluginCapabilitiesTest, NullDevice_RawFormat_ReturnsCanRead)
{
    // A1 → B1 → C1：device 为空且 format 为 RAW → CanRead
    QImageIOPlugin::Capabilities cap = plugin.capabilities(nullptr, "CR2");
    EXPECT_TRUE(cap & QImageIOPlugin::CanRead);
}

TEST_F(FreeimageQt5PluginCapabilitiesTest, NullDevice_LowerCaseRawFormat_ReturnsCanRead)
{
    // A1 → B1 → C1：format 小写经 toUpper() 后命中 keys() → CanRead
    QImageIOPlugin::Capabilities cap = plugin.capabilities(nullptr, "cr2");
    EXPECT_TRUE(cap & QImageIOPlugin::CanRead);
}

// 参数化：遍历 keys() 中所有 RAW 格式，device=null 均应返回 CanRead
class NullDeviceRawKeysParamTest
    : public FreeimageQt5PluginCapabilitiesTest,
      public ::testing::WithParamInterface<QString> {};

TEST_P(NullDeviceRawKeysParamTest, NullDevice_AllRawKeys_ReturnCanRead)
{
    QString key = GetParam();
    QImageIOPlugin::Capabilities cap = plugin.capabilities(nullptr, key.toUtf8());
    EXPECT_TRUE(cap & QImageIOPlugin::CanRead)
        << "RAW key should report CanRead with null device: " << key.toStdString();
}

INSTANTIATE_TEST_SUITE_P(AllRawKeys, NullDeviceRawKeysParamTest,
    ::testing::ValuesIn(FreeimageQt5Plugin().keys()));

TEST_F(FreeimageQt5PluginCapabilitiesTest, NullDevice_TifFormat_ReturnsNoCapability)
{
    // A2 → B1 → C2：device 为空且 format=="tif"（非 RAW）→ 不返回 CanRead
    QImageIOPlugin::Capabilities cap = plugin.capabilities(nullptr, "tif");
    EXPECT_FALSE(cap & QImageIOPlugin::CanRead);
}

TEST_F(FreeimageQt5PluginCapabilitiesTest, NullDevice_TiffFormat_ReturnsNoCapability)
{
    // A3 → B1 → C2：device 为空且 format=="tiff"（非 RAW）→ 不返回 CanRead
    QImageIOPlugin::Capabilities cap = plugin.capabilities(nullptr, "tiff");
    EXPECT_FALSE(cap & QImageIOPlugin::CanRead);
}

TEST_F(FreeimageQt5PluginCapabilitiesTest, NullDevice_NonRawNonTiffFormat_ReturnsNoCapability)
{
    // A4：非 RAW、非 tif/tiff → 跳过 if 块 → 无任何能力
    QImageIOPlugin::Capabilities cap = plugin.capabilities(nullptr, "png");
    EXPECT_FALSE(cap & QImageIOPlugin::CanRead);
    EXPECT_EQ(cap, QImageIOPlugin::Capabilities());
}

TEST_F(FreeimageQt5PluginCapabilitiesTest, NullDevice_EmptyFormat_ReturnsNoCapability)
{
    // A4：空 format → 既非 RAW 也非 tif/tiff → 无能力
    QImageIOPlugin::Capabilities cap = plugin.capabilities(nullptr, "");
    EXPECT_EQ(cap, QImageIOPlugin::Capabilities());
}

// ---------------------------------------------------------------------------
// 非 null device 分支（content sniffing）
// ---------------------------------------------------------------------------

TEST_F(FreeimageQt5PluginCapabilitiesTest,
       Device_Readable_CanReadStubbedTrue_RawFormat_ReturnsCanRead)
{
    // A1 → B2 → D1：device 可读且 canRead=true → CanRead
    QBuffer buffer;
    buffer.open(QIODevice::ReadOnly);

    stub_ext::StubExt stub;
    stub.set_lamda(static_cast<bool (*)(QIODevice *)>(&RawIOHandler::canRead),
                   [](QIODevice *) { return true; });

    QImageIOPlugin::Capabilities cap = plugin.capabilities(&buffer, "CR2");
    EXPECT_TRUE(cap & QImageIOPlugin::CanRead);
}

TEST_F(FreeimageQt5PluginCapabilitiesTest,
       Device_Readable_CanReadStubbedTrue_TifFormat_ReturnsCanRead)
{
    // A2 → B2 → D1：format=="tif" 也可经 content sniffing 返回 CanRead
    QBuffer buffer;
    buffer.open(QIODevice::ReadOnly);

    stub_ext::StubExt stub;
    stub.set_lamda(static_cast<bool (*)(QIODevice *)>(&RawIOHandler::canRead),
                   [](QIODevice *) { return true; });

    QImageIOPlugin::Capabilities cap = plugin.capabilities(&buffer, "tif");
    EXPECT_TRUE(cap & QImageIOPlugin::CanRead);
}

TEST_F(FreeimageQt5PluginCapabilitiesTest,
       Device_Readable_CanReadStubbedFalse_RawFormat_ReturnsNone)
{
    // A1 → B2 → D2：device 可读但 canRead=false → 不返回 CanRead
    QBuffer buffer;
    buffer.open(QIODevice::ReadOnly);

    stub_ext::StubExt stub;
    stub.set_lamda(static_cast<bool (*)(QIODevice *)>(&RawIOHandler::canRead),
                   [](QIODevice *) { return false; });

    QImageIOPlugin::Capabilities cap = plugin.capabilities(&buffer, "CR2");
    EXPECT_FALSE(cap & QImageIOPlugin::CanRead);
}

TEST_F(FreeimageQt5PluginCapabilitiesTest,
       Device_NotReadable_RawFormat_ReturnsNoCapability)
{
    // A1 → B2 → D3：device 不可读 → isReadable() 短路 → 不返回 CanRead
    QBuffer buffer;
    // 不 open()，buffer 不可读

    QImageIOPlugin::Capabilities cap = plugin.capabilities(&buffer, "CR2");
    EXPECT_FALSE(cap & QImageIOPlugin::CanRead);
}

TEST_F(FreeimageQt5PluginCapabilitiesTest,
       Device_Readable_CanReadStubbedTrue_NonRawFormat_ReturnsNone)
{
    // A4：非 RAW/tif/tiff → 跳过 if 块，无论 device 状态 → 无能力
    QBuffer buffer;
    buffer.open(QIODevice::ReadOnly);

    stub_ext::StubExt stub;
    stub.set_lamda(static_cast<bool (*)(QIODevice *)>(&RawIOHandler::canRead),
                   [](QIODevice *) { return true; });

    QImageIOPlugin::Capabilities cap = plugin.capabilities(&buffer, "png");
    EXPECT_FALSE(cap & QImageIOPlugin::CanRead);
    EXPECT_EQ(cap, QImageIOPlugin::Capabilities());
}
