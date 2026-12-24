// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls as QQC2
import QtQuick.Templates as T
import org.kde.kirigami as Kirigami

T.AbstractButton {
    id: button

    property bool filled: false // stands on a surface of its own

    implicitWidth: Kirigami.Units.iconSizes.small + Kirigami.Units.largeSpacing * 2
    implicitHeight: implicitWidth
    icon.width: Kirigami.Units.iconSizes.small
    icon.height: Kirigami.Units.iconSizes.small
    hoverEnabled: true
    focusPolicy: Qt.TabFocus

    QQC2.ToolTip.text: text
    QQC2.ToolTip.visible: hovered && text.length > 0
    QQC2.ToolTip.delay: Kirigami.Units.toolTipDelay

    contentItem: Item {
        Kirigami.Icon {
            anchors.centerIn: parent
            width: button.icon.width
            height: button.icon.height
            source: button.icon.name
            isMask: true
            color: Kirigami.Theme.textColor
        }
    }
    background: Rectangle {
        radius: height / 2
        color: Qt.alpha(Kirigami.Theme.textColor, button.pressed ? 0.18 : button.hovered || button.checked ? 0.1
                                                                         : button.filled ? 0.06 : 0)
        border.width: button.visualFocus ? 2 : 0
        border.color: Kirigami.Theme.focusColor
        Behavior on color { ColorAnimation { duration: Kirigami.Units.shortDuration } }
    }
}
