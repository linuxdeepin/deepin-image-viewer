// SPDX-FileCopyrightText: 2024-2026 UnionTech Software Technology Co., Ltd.
//
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import org.deepin.image.viewer 1.0 as IV

Loader {
    id: pathViewItemLoader

    property alias frameCount: imageInfo.frameCount
    // model.frameIndex
    required property int frameIndex
    // model.imageUrl
    required property url imageUrl

    // 该行是否需要显示/预加载：只控制是否给 Image 赋 source，
    // 不再通过卸载 Loader 来关闭，避免切换时反复重建委托与显示纹理。
    readonly property bool loadEnabled: PathView.isCurrentItem
        || (PathView.onPath && PathView.view ? PathView.view.preloadNeighbors : false)

    // 透传快速切换标志。BaseImageDelegate.rapidSwitching 读取的是 parent.rapidSwitching，
    // 而 parent 就是本 Loader；此前未定义该属性导致其恒为 undefined（既报 warning，
    // 又使快速切换无法降级为小尺寸预览）。这里补上透传。
    readonly property bool rapidSwitching: PathView.view ? PathView.view.rapidSwitching : false

    function updateLoaderSource() {
        if (active && imageInfo.delegateSource) {
            setSource(imageInfo.delegateSource, {
                "source": loadEnabled ? imageUrl : "",
                "type": imageInfo.type,
                "frameIndex": pathViewItemLoader.frameIndex
            });
        }
    }

    // 环内委托常驻：切换时不再销毁并重建 NormalImageDelegate 及其 Image 纹理，
    // 仅通过下方 Binding 更新 source（离屏时置空以释放纹理）。
    active: true
    asynchronous: true
    enabled: PathView.isCurrentItem
    height: PathView.view.height
    opacity: PathView.delegateOpacity
    visible: loadEnabled
    width: PathView.view.width

    // 当前图片路径变更时，图片类型 delegateSource 不一定变更，
    // 绑定 source 和 frameIndex 变更以在同类型下更新显示图片
    Binding {
        property: "source"
        target: pathViewItemLoader.item
        // 复用同一个 Image：需要显示时赋真实路径，离屏时置空以释放显示纹理。
        value: pathViewItemLoader.loadEnabled ? pathViewItemLoader.imageUrl : ""
        when: Loader.Ready === pathViewItemLoader.status
    }

    Binding {
        property: "frameIndex"
        target: pathViewItemLoader.item
        value: pathViewItemLoader.frameIndex
        when: Loader.Ready === pathViewItemLoader.status
    }

    Binding {
        property: "offset"
        target: pathViewItemLoader.item
        value: pathViewItemLoader.PathView.delegateOffset
        when: Loader.Ready === pathViewItemLoader.status
    }

    // TODO: 这部分组件也应移动到 Component 中，再抽象一层组件，不提前创建
    IV.ImageInfo {
        id: imageInfo

        property url delegateSource
        property bool isCurrentItem: pathViewItemLoader.PathView.isCurrentItem

        function checkDelegateSource() {
            if (IV.ImageInfo.Ready !== status && IV.ImageInfo.Error !== status) {
                return;
            }
            if (!imageInfo.exists) {
                delegateSource = "qrc:/qt/qml/IVModule/qml/ImageDelegate/NonexistImageDelegate.qml";
                return;
            }
            switch (type) {
            case IV.Types.NormalImage:
                delegateSource = "qrc:/qt/qml/IVModule/qml/ImageDelegate/NormalImageDelegate.qml";
                return;
            case IV.Types.DynamicImage:
                delegateSource = "qrc:/qt/qml/IVModule/qml/ImageDelegate/DynamicImageDelegate.qml";
                return;
            case IV.Types.SvgImage:
                delegateSource = "qrc:/qt/qml/IVModule/qml/ImageDelegate/SvgImageDelegate.qml";
                return;
            case IV.Types.MultiImage:
                // PathView 替换 ListView 后，不再单独展开多页图，而是每页单独更新
                // delegateSource = "qrc:/qt/qml/IVModule/qml/ImageDelegate/MultiImageDelegate.qml";
                delegateSource = "qrc:/qt/qml/IVModule/qml/ImageDelegate/NormalImageDelegate.qml";
                return;
            default:
                // Default is damaged image.
                delegateSource = "qrc:/qt/qml/IVModule/qml/ImageDelegate/DamagedImageDelegate.qml";
                return;
            }
        }

        // 环内行数固定（PathViewProxyModel 为 5 行），常驻加载图片基础信息
        // （类型/尺寸/100x100 缩略图），使 delegate 类型稳定、不因离开/进入视野被替换；
        // 真正的大图显示仍由上方 Binding 依据 loadEnabled 控制，离屏时置空释放纹理。
        source: pathViewItemLoader.imageUrl

        onDelegateSourceChanged: {
            updateLoaderSource();
        }

        // InfoChange 在图片文件变更时触发，此时图片文件路径不变，文件内容被替换、删除
        onInfoChanged: {
            if (isCurrentItem) {
                IV.GControl.currentFrameIndex = 0;
            }
            checkDelegateSource();
            var temp = delegateSource;
            delegateSource = "";
            delegateSource = temp;
        }
        onIsCurrentItemChanged: checkDelegateSource()
        onStatusChanged: checkDelegateSource()
    }
}
