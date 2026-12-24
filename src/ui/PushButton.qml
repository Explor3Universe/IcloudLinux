// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Templates as T
import org.kde.kirigami as Kirigami

// The one thing to do here is "primary": ink on paper, turned around.
T.AbstractButton {
    id: button

    property bool primary: false
    readonly property color ink: primary ? Kirigami.Theme.backgroundColor : Kirigami.Theme.textColor

    implicitWidth: Math.max(Kirigami.Units.gridUnit * 5, label.implicitWidth + Kirigami.Units.gridUnit * 2)
    implicitHeight: Math.round(Kirigami.Units.gridUnit * 1.9)
    hoverEnabled: true
    focusPolicy: Qt.StrongFocus

    contentItem: Label {
        id: label
        text: button.text
        color: button.ink
        horizontalAlignment: Text.AlignHCenter
        font.weight: button.primary ? Font.DemiBold : Font.Normal
    }
    background: Rectangle {
        radius: Kirigami.Units.cornerRadius * 1.6
        color: Qt.alpha(Kirigami.Theme.textColor,
                        button.primary ? (button.pressed ? 0.75 : button.hovered ? 0.88 : 1)
                                       : (button.pressed ? 0.2 : button.hovered ? 0.14 : 0.08))
        Behavior on color { ColorAnimation { duration: Kirigami.Units.shortDuration } }
        Rectangle {
            anchors.fill: parent
            anchors.margins: -3
            radius: parent.radius + 3
            color: "transparent"
            border.width: 2
            border.color: Kirigami.Theme.focusColor
            visible: button.visualFocus
        }
    }
}
