// SPDX-FileCopyrightText: 2023 - 2026 UnionTech Software Technology Co., Ltd.
//
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtQuick.Layouts
import QtQuick.Controls
import org.deepin.dtk 1.0
import org.deepin.dtk.style 1.0 as DS
import "../"

Control {
    id: control

    property Component action: ActionButton {
        Accessible.name: "PropertyActionButton"
        Layout.alignment: Qt.AlignRight
        visible: control.iconName

        onClicked: control.clicked()

        icon {
            height: 14
            name: control.iconName
            width: 14
        }
    }
    property int contrlImplicitWidth: 66
    property int contrlIntimplicitHeight: 40
    property int corners: RoundRectangle.NoneCorner
    property string description
    property int descriptionWidth: control.width - control.leftPadding - control.rightPadding
    property string iconName
    property Palette infoTextColor: Palette {
        normal: Qt.rgba(0, 0, 0, 1)
        normalDark: Qt.rgba(1, 1, 1, 1)
    }
    property Palette sectionTextColor: Palette {
        normal: Qt.rgba(0, 0, 0, 0.6)
        normalDark: Qt.rgba(1, 1, 1, 0.6)
    }
    property string title

    signal clicked

    // 允许接收焦点，点击时可以转移其他元素的焦点
    focus: true

    // 点击时获取焦点，使用 forceActiveFocus 确保能跨焦点作用域抢走焦点
    MouseArea {
        anchors.fill: parent
        onClicked: {
            control.forceActiveFocus();
        }
        cursorShape: Qt.ArrowCursor
    }

    bottomPadding: 4
    implicitWidth: contrlImplicitWidth
    leftPadding: 10
    rightPadding: 10
    topPadding: 3

    background: RoundRectangle {
        color: Qt.rgba(0, 0, 0, 0.05)
        corners: control.corners
        implicitHeight: contrlIntimplicitHeight
        implicitWidth: contrlImplicitWidth
        radius: Style.control.radius
    }
    contentItem: ColumnLayout {
        spacing: 0

        ElideLabel {
            Layout.fillWidth: true
            // 系数微调整以满足默认字号标签均显示的效果
            Layout.minimumWidth: descriptionWidth + 5
            color: control.ColorSelector.sectionTextColor
            font: DTK.fontManager.t10
            sourceText: control.title
            tipsColor: control.palette.toolTipText
            Accessible.name: "PropertyItemDelegate_ElideLabel"
            Accessible.role: Accessible.Pane
        }

        RowLayout {
            id: content

            ElideLabel {
                Layout.fillWidth: true
                color: control.ColorSelector.infoTextColor
                sourceText: control.description
                tipsColor: control.palette.toolTipText
                width: descriptionWidth
                Accessible.name: "PropertyItemDelegate_ContentElideLabel"
                Accessible.role: Accessible.Pane
            }

            Loader {
                Layout.rightMargin: 5
                sourceComponent: control.action
            }
        }
    }
}
