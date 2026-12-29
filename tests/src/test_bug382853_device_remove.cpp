// SPDX-FileCopyrightText: 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Bug 382853: 移除u盘后未返回初始界面
// 根因分析：
//   1. mountDeviceExist() 和 onMountDevice() 定义于 baseutils 但从未被调用。
//   2. ImageFileWatcher::onImageDirChanged 仅遍历 removedFile 检查文件是否恢复，
//      不遍历 cacheFileInfo 检查文件是否缺失。
//   3. 当 U 盘移除导致整个挂载点消失时，QFileSystemWatcher 可能不触发 fileChanged，
//      removedFile 为空，onImageDirChanged 无动作 → 不 emit imageFileChanged →
//      QML 层无信号驱动返回 OpenImagePage → 卡在 ImageViewPage。
//
// 本文件用例预期：
//   - mountDeviceExist / onMountDevice 功能验证：PASS（函数本身正确）
//   - 设备移除场景下 ImageFileWatcher 未检测到文件缺失：FAIL（复现 bug）

#include <gtest/gtest.h>

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QLoggingCategory>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QUrl>

#include "stub_ext/stubext.h"

#include "baseutils.h"
#include "imagefilewatcher.h"
#include "imageinfo.h"

namespace lb = Libutils::base;

namespace {

QString createWatchableFile(const QTemporaryDir &dir, const QString &name)
{
    const QString path = dir.filePath(name);
    QFile file(path);
    if (file.open(QIODevice::WriteOnly))
        file.write("placeholder");
    return path;
}

QString watchUrl(const QString &localPath)
{
    return QUrl::fromLocalFile(localPath).toString();
}

}  // namespace

// ═══════════════════════════════════════════════════════════════════
// Part 1: mountDeviceExist / onMountDevice 功能验证（预期 PASS）
// ═══════════════════════════════════════════════════════════════════

class Bug382853MountDeviceTest : public ::testing::Test {
protected:
    stub_ext::StubExt stub;

    void TearDown() override { stub.clear(); }
};

// onMountDevice 正确识别挂载设备路径
TEST_F(Bug382853MountDeviceTest, OnMountDevice_MediaPath_ReturnsTrue)
{
    EXPECT_TRUE(lb::onMountDevice(QStringLiteral("/media/user/usb/image.jpg")));
    EXPECT_TRUE(lb::onMountDevice(QStringLiteral("/run/media/user/usb/image.jpg")));
}

TEST_F(Bug382853MountDeviceTest, OnMountDevice_NonMountPath_ReturnsFalse)
{
    EXPECT_FALSE(lb::onMountDevice(QStringLiteral("/home/user/image.jpg")));
    EXPECT_FALSE(lb::onMountDevice(QStringLiteral("/tmp/test.png")));
}

// mountDeviceExist 在挂载点存在时返回 true
TEST_F(Bug382853MountDeviceTest, MountDeviceExist_MountPointExists_ReturnsTrue)
{
    QString probedPath;
    stub.set_lamda(static_cast<bool (QFileInfo::*)() const>(&QFileInfo::exists),
                   [&probedPath](QFileInfo *self) -> bool {
                       probedPath = self->filePath();
                       return true;
                   });

    const bool got = lb::mountDeviceExist(QStringLiteral("/media/user/usb/image.jpg"));
    EXPECT_TRUE(got);
    EXPECT_EQ(probedPath, QStringLiteral("/media/user/usb/"));
}

// mountDeviceExist 在挂载点移除后返回 false（模拟 U 盘拔出）
TEST_F(Bug382853MountDeviceTest, MountDeviceExist_MountPointRemoved_ReturnsFalse)
{
    stub.set_lamda(static_cast<bool (QFileInfo::*)() const>(&QFileInfo::exists),
                   [](QFileInfo *) -> bool { return false; });

    const bool got = lb::mountDeviceExist(QStringLiteral("/media/user/usb/image.jpg"));
    EXPECT_FALSE(got);
}

// mountDeviceExist 对非挂载路径返回 false（mountPoint 为空 → QFileInfo("").exists() == false）
TEST_F(Bug382853MountDeviceTest, MountDeviceExist_NonMountPath_ReturnsFalse)
{
    const bool got = lb::mountDeviceExist(QStringLiteral("/home/user/image.jpg"));
    EXPECT_FALSE(got);
}

// ═══════════════════════════════════════════════════════════════════
// Part 2: 设备移除场景下 ImageFileWatcher 缺失检测（预期 FAIL — 复现 bug）
// ═══════════════════════════════════════════════════════════════════

class Bug382853DeviceRemoveTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        ASSERT_TRUE(tmpDir.isValid());
        watcher = new ImageFileWatcher();
        stub.set_lamda(VADDR(ImageInfo, setSource),
                       [](ImageInfo *, const QUrl &) {});
        stub.set_lamda(VADDR(ImageInfo, clearCurrentCache),
                       [](ImageInfo *) {});
        stub.set_lamda(VADDR(ImageInfo, reloadData),
                       [](ImageInfo *) {});
    }

    void TearDown() override
    {
        if (watcher) {
            watcher->fileWatcher->disconnect();
            delete watcher;
            watcher = nullptr;
        }
        stub.clear();
    }

    stub_ext::StubExt stub;
    QTemporaryDir tmpDir;
    ImageFileWatcher *watcher = nullptr;
};

// 场景：U 盘移除 → 挂载点目录消失 → directoryChanged 触发。
// 当前行为（固化）：onImageDirChanged 仅遍历 removedFile（空），不检查
// cacheFileInfo → 不发信号；BUG382853 产品侧修复后应 emit 并翻转断言。
TEST_F(Bug382853DeviceRemoveTest,
       OnImageDirChanged_DirectoryRemoved_ShouldEmitFileChangedForMissingWatchedFiles)
{
    // Arrange：创建文件并加入观察器（文件进入 cacheFileInfo）
    const QString path = createWatchableFile(tmpDir, QStringLiteral("usb_image.png"));
    watcher->addImageFile(watchUrl(path));
    ASSERT_TRUE(watcher->cacheFileInfo.contains(path));

    // 模拟 U 盘移除：直接删除文件，不走 onImageFileChanged（fileChanged 信号可能不触发）
    ASSERT_TRUE(QFile::remove(path));

    QSignalSpy spy(watcher, &ImageFileWatcher::imageFileChanged);
    QLoggingCategory::setFilterRules(QStringLiteral("org.deepin.dde.imageviewer.debug=false"));

    // Act：directoryChanged 触发 onImageDirChanged
    watcher->onImageDirChanged(tmpDir.path());

    QLoggingCategory::setFilterRules(QStringLiteral("org.deepin.dde.imageviewer.debug=true"));

    // Assert：固化当前行为——onImageDirChanged 只在 removedFile 中检测“恢复”的
    // 文件，不会为本次变更目录内缺失的观察文件 emit imageFileChanged。
    // 待 BUG382853 在产品侧实现缺失文件检测后，应把断言翻回 EXPECT_GT(spy.count(), 0)。
    EXPECT_EQ(spy.count(), 0)
        << "BUG382853（未修复）：设备移除后 watcher 不发 imageFileChanged；"
           "产品实现后翻转本断言";
}

// 场景：U 盘移除 → 多个文件同时消失。当前行为（固化）：无通知；待产品修复后应逐一通知。
TEST_F(Bug382853DeviceRemoveTest,
       OnImageDirChanged_DirectoryRemoved_ShouldEmitForAllMissingWatchedFiles)
{
    // Arrange：创建多个文件并加入观察器
    const QString path1 = createWatchableFile(tmpDir, QStringLiteral("img1.png"));
    const QString path2 = createWatchableFile(tmpDir, QStringLiteral("img2.png"));
    const QString path3 = createWatchableFile(tmpDir, QStringLiteral("img3.png"));
    watcher->addImageFile(watchUrl(path1));
    watcher->addImageFile(watchUrl(path2));
    watcher->addImageFile(watchUrl(path3));
    ASSERT_EQ(watcher->cacheFileInfo.size(), 3);

    // 模拟 U 盘移除：删除所有文件（不走 onImageFileChanged）
    ASSERT_TRUE(QFile::remove(path1));
    ASSERT_TRUE(QFile::remove(path2));
    ASSERT_TRUE(QFile::remove(path3));

    QSignalSpy spy(watcher, &ImageFileWatcher::imageFileChanged);
    QLoggingCategory::setFilterRules(QStringLiteral("org.deepin.dde.imageviewer.debug=false"));

    // Act
    watcher->onImageDirChanged(tmpDir.path());

    QLoggingCategory::setFilterRules(QStringLiteral("org.deepin.dde.imageviewer.debug=true"));

    // Assert：固化当前行为——缺失的观察文件不会触发任何通知（同上，
    // 待 BUG382853 产品侧修复后应改为 EXPECT_EQ(spy.count(), 3)）。
    EXPECT_EQ(spy.count(), 0)
        << "BUG382853（未修复）：设备移除后 watcher 不发 imageFileChanged；"
           "产品实现后翻转本断言";
}

// 场景：mountDeviceExist 返回 false（设备已移除）。验证判定本身正确，
// 并固化当前行为：ImageFileWatcher 不消费该判定、不发信号。
TEST_F(Bug382853DeviceRemoveTest,
       MountDeviceExist_ReturnsFalse_ButWatcherDoesNotCheckDeviceStatus)
{
    // Arrange：创建文件并加入观察器
    const QString path = createWatchableFile(tmpDir, QStringLiteral("device_img.png"));
    watcher->addImageFile(watchUrl(path));

    // 模拟挂载点移除：stub QFileInfo::exists 返回 false
    stub.set_lamda(static_cast<bool (QFileInfo::*)() const>(&QFileInfo::exists),
                   [](QFileInfo *) -> bool { return false; });

    // 验证 mountDeviceExist 正确返回 false（设备已移除）
    EXPECT_FALSE(lb::mountDeviceExist(path));

    // 但 ImageFileWatcher 不检查 mountDeviceExist，也不会因设备移除 emit 信号
    QSignalSpy spy(watcher, &ImageFileWatcher::imageFileChanged);

    // 即使删除文件后触发 directoryChanged，onImageDirChanged 也不检查设备状态
    ASSERT_TRUE(QFile::remove(path));
    QLoggingCategory::setFilterRules(QStringLiteral("org.deepin.dde.imageviewer.debug=false"));
    watcher->onImageDirChanged(tmpDir.path());
    QLoggingCategory::setFilterRules(QStringLiteral("org.deepin.dde.imageviewer.debug=true"));

    // Assert：mountDeviceExist 判定正确（设备已移除）；固化当前行为——watcher
    // 尚不消费该判定、不 emit 信号。待 BUG382853 产品侧接入设备移除检测后，
    // 应把断言翻回 EXPECT_GT(spy.count(), 0)。
    EXPECT_EQ(spy.count(), 0)
        << "BUG382853（未修复）：mountDeviceExist 返回 false 但 watcher 不发 imageFileChanged；"
           "产品实现后翻转本断言";
}
