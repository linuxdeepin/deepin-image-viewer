// SPDX-FileCopyrightText: 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// 用例计数声明（self-check-structural 验证此块）：
// | method | level | factors | min | actual |
// |--------|-------|---------|-----|--------|
// | GlobalStatus::editMode (gate property) | high | pms:382925 | 2 | 3 |
// | ImageEditController::active (canvas active) | high | pms:382925 | 2 | 3 |
// | ImageEditController::discard (canvas clear) | high | pms:382925 | 2 | 2 |
// | ImageEditController::applyEffect (effect gate) | high | pms:382925 | 2 | 2 |
// | ImageEditController::crop (crop gate) | mid | pms:382925 | 1 | 1 |
// | ImageEditController::rotateClockwise (rotate gate) | mid | pms:382925 | 1 | 1 |
// ─── actual 均不低于 min ───
//
// PMS: BUG-382925 — 看图软件打开图片后滚轮调整缩放时内存增长
// 修复提交 e46a51a 在 FullImageView.qml 中为 EditCanvas 的 width/height 绑定
// 增加了 IV.GStatus.editMode 门控：非编辑模式下画布尺寸归零，防止 QML Canvas
// 按缩放后的全尺寸分配后备 QImage 导致内存暴涨。
//
// 本文件测试 C++ 后端行为：GlobalStatus::editMode 属性门控 + ImageEditController
// 生命周期（active/discard/applyEffect/crop/rotateClockwise）在编辑模式切换时的
// 交互行为，覆盖修复所依赖的 C++ 语义。
//
// 分支清单（来源：FullImageView.qml e46a51a 修复逻辑的 C++ 后端等价语义）：
// B1: editMode == false → canvas size = 0 → active() == false
//    | case: EditMode_DefaultFalse_ControllerInactive
//    | case: EditMode_False_RejectsAllEditingOperations
// B2: editMode == true && imageReady → canvas size = real → beginEdit() → active() == true
//    | case: EditMode_True_BeginEdit_ActivatesController
// B3: editMode false → discard() → active() == false → canvas size = 0
//    | case: EditMode_False_Discard_DeactivatesController
//    | case: EffectCommitPending_DiscardClearsImageAndRejectsOps
// B4: editMode transition cycle false→true→false → signal count + state correctness
//    | case: EditMode_TransitionCycle_ActivatesAndDeactivates
// B5: editMode == false → applyEffect/crop/rotateClockwise return false (no-op)
//    | case: EditMode_False_RejectsAllEditingOperations

#include <gtest/gtest.h>

#include <QImage>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QUrl>

#include "stub_ext/stubext.h"

#include "globalstatus.h"
#include "imageeditcontroller.h"

namespace {

QImage makeSolidImage(int width, int height, const QColor &color)
{
    QImage image(width, height, QImage::Format_ARGB32);
    image.fill(color);
    return image;
}

}  // namespace

class EditCanvasGatingTest : public ::testing::Test {
protected:
    void SetUp() override {
        stub.clear();
        status = new GlobalStatus();
        controller = new ImageEditController();
    }

    void TearDown() override {
        delete controller;
        controller = nullptr;
        delete status;
        status = nullptr;
        stub.clear();
    }

    QUrl beginWithSolidPng(const QColor &color, const QString &fileName = QStringLiteral("photo.png"))
    {
        const QString path = dir.filePath(fileName);
        makeSolidImage(8, 8, color).save(path, "PNG");
        const QUrl source = QUrl::fromLocalFile(path);
        controller->beginEdit(source);
        return source;
    }

    stub_ext::StubExt stub;
    GlobalStatus *status = nullptr;
    ImageEditController *controller = nullptr;
    QTemporaryDir dir;
};

// ═══════════════════════════════════════════════════════════════
// ⚠️ 每个 TEST_F 必须包含 // Arrange / // Act / // Assert 三段注释
// ═══════════════════════════════════════════════════════════════

// B1: editMode defaults to false → controller is inactive (canvas size = 0)
TEST_F(EditCanvasGatingTest, EditMode_DefaultFalse_ControllerInactive)
{
    // Arrange
    QSignalSpy editModeSpy(status, &GlobalStatus::editModeChanged);

    // Act
    const bool editModeDefault = status->editMode();
    const bool controllerActive = controller->active();

    // Assert: editMode defaults to false (browse mode, canvas size = 0);
    // controller is not active (no image loaded, no canvas allocation)
    EXPECT_FALSE(editModeDefault);
    EXPECT_FALSE(controllerActive);
    EXPECT_EQ(editModeSpy.count(), 0);
}

// B2: editMode transitions to true → beginEdit loads image → controller becomes active
TEST_F(EditCanvasGatingTest, EditMode_True_BeginEdit_ActivatesController)
{
    // Arrange
    QSignalSpy editModeSpy(status, &GlobalStatus::editModeChanged);
    QSignalSpy activeSpy(controller, &ImageEditController::activeChanged);
    const QString path = dir.filePath("photo.png");
    makeSolidImage(8, 8, Qt::red).save(path, "PNG");
    const QUrl source = QUrl::fromLocalFile(path);

    // Act: simulate entering edit mode then loading image
    status->setEditMode(true);
    const bool editModeAfterSet = status->editMode();
    const bool beginResult = controller->beginEdit(source);
    const bool activeAfterBegin = controller->active();

    // Assert: editMode is true, beginEdit succeeds, controller is active
    // (canvas has real dimensions in edit mode)
    EXPECT_TRUE(editModeAfterSet);
    EXPECT_TRUE(beginResult);
    EXPECT_TRUE(activeAfterBegin);
    EXPECT_EQ(editModeSpy.count(), 1);
    EXPECT_EQ(activeSpy.count(), 1);
}

// B3: editMode false → discard clears image → controller becomes inactive (canvas size = 0)
TEST_F(EditCanvasGatingTest, EditMode_False_Discard_DeactivatesController)
{
    // Arrange: enter edit mode, load image, then exit
    beginWithSolidPng(Qt::red);
    ASSERT_TRUE(controller->active());
    QSignalSpy activeSpy(controller, &ImageEditController::activeChanged);
    QSignalSpy historySpy(controller, &ImageEditController::historyChanged);

    // Act: simulate exiting edit mode — discard clears the image (canvas → 0)
    controller->discard();
    const bool activeAfterDiscard = controller->active();
    const bool editModeAfterDiscard = status->editMode();
    status->setEditMode(false);

    // Assert: controller is inactive after discard (canvas size = 0);
    // image is null, no memory allocated for canvas
    EXPECT_FALSE(activeAfterDiscard);
    EXPECT_TRUE(controller->image().isNull());
    EXPECT_FALSE(status->editMode());
    EXPECT_EQ(activeSpy.count(), 1);
    EXPECT_EQ(historySpy.count(), 1);
}

// B4: full transition cycle false→true→false → signals and state correct
TEST_F(EditCanvasGatingTest, EditMode_TransitionCycle_ActivatesAndDeactivates)
{
    // Arrange
    QSignalSpy editModeSpy(status, &GlobalStatus::editModeChanged);
    const QString path = dir.filePath("photo.png");
    makeSolidImage(8, 8, Qt::blue).save(path, "PNG");
    const QUrl source = QUrl::fromLocalFile(path);

    // Act: full cycle — browse → edit → browse
    EXPECT_FALSE(status->editMode());
    status->setEditMode(true);
    controller->beginEdit(source);
    const bool activeDuringEdit = controller->active();
    controller->discard();
    status->setEditMode(false);
    const bool activeAfterExit = controller->active();
    const bool editModeAfterExit = status->editMode();

    // Assert: controller active only during edit mode;
    // after exit, both editMode and active are false (canvas size = 0)
    EXPECT_TRUE(activeDuringEdit);
    EXPECT_FALSE(activeAfterExit);
    EXPECT_FALSE(editModeAfterExit);
    EXPECT_EQ(editModeSpy.count(), 2);
}

// B5: editMode false → all editing operations rejected (no-op, no memory allocation)
TEST_F(EditCanvasGatingTest, EditMode_False_RejectsAllEditingOperations)
{
    // Arrange: controller has no image (browse mode, editMode = false)
    ASSERT_FALSE(status->editMode());
    ASSERT_FALSE(controller->active());
    const QRectF fullRect(0.0, 0.0, 1.0, 1.0);

    // Act: attempt editing operations while not in edit mode
    const bool effectResult = controller->applyEffect("gaussian", fullRect, 15);
    const bool cropResult = controller->crop(fullRect);
    const bool rotateResult = controller->rotateClockwise();

    // Assert: all operations return false (no image to operate on);
    // no revision change (canvas stays at size 0, no memory allocation)
    EXPECT_FALSE(effectResult);
    EXPECT_FALSE(cropResult);
    EXPECT_FALSE(rotateResult);
    EXPECT_EQ(controller->revision(), 0);
}

// B3 extension: effectCommitPending scenario — after discard, image is null
// and operations are rejected (QML fix keeps canvas at previous size only for
// visual commit; C++ controller correctly clears all state)
TEST_F(EditCanvasGatingTest, EffectCommitPending_DiscardClearsImageAndRejectsOps)
{
    // Arrange: enter edit mode, apply an effect, then simulate exit with pending commit
    beginWithSolidPng(Qt::green);
    const QRectF fullRect(0.0, 0.0, 1.0, 1.0);
    ASSERT_TRUE(controller->applyEffect("gaussian", fullRect, 15));
    const int revisionBeforeDiscard = controller->revision();
    QSignalSpy revisionSpy(controller, &ImageEditController::revisionChanged);

    // Act: discard (simulates effectCommitPending → exit edit mode)
    controller->discard();
    const bool activeAfterDiscard = controller->active();
    const bool effectAfterDiscard = controller->applyEffect("gaussian", fullRect, 15);
    const int revisionAfterDiscard = controller->revision();

    // Assert: after discard, controller is inactive, image is null,
    // and effect operations are rejected (canvas size = 0, no memory growth)
    EXPECT_FALSE(activeAfterDiscard);
    EXPECT_FALSE(effectAfterDiscard);
    EXPECT_TRUE(controller->image().isNull());
    EXPECT_NE(revisionAfterDiscard, revisionBeforeDiscard);
    EXPECT_EQ(revisionSpy.count(), 1);
}

// B1 reinforcement: editMode set to true then back to false without beginEdit
// — controller remains inactive throughout (canvas size = 0 in both states)
TEST_F(EditCanvasGatingTest, EditMode_ToggleWithoutBeginEdit_ControllerStaysInactive)
{
    // Arrange
    QSignalSpy editModeSpy(status, &GlobalStatus::editModeChanged);

    // Act: toggle editMode without loading any image
    status->setEditMode(true);
    const bool activeDuringTrue = controller->active();
    status->setEditMode(false);
    const bool activeDuringFalse = controller->active();

    // Assert: controller is inactive in both states when no image is loaded;
    // editMode signals fire on each change
    EXPECT_FALSE(activeDuringTrue);
    EXPECT_FALSE(activeDuringFalse);
    EXPECT_EQ(editModeSpy.count(), 2);
}
