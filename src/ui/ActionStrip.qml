// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Layouts
import QtQuick.Templates as T
import org.kde.kirigami as Kirigami

// A row of equal actions on a common surface.
Rectangle {
    id: strip

    property list<T.Action> actions

    implicitHeight: Math.round(Kirigami.Units.gridUnit * 3.4)
    radius: Kirigami.Units.cornerRadius * 2
    color: Qt.alpha(Kirigami.Theme.textColor, 0.07)

    RowLayout {
        anchors.fill: parent
        anchors.margins: 3
        spacing: 3

        Repeater {
            model: strip.actions
            T.AbstractButton {
                id: button
                required property T.Action modelData
                action: modelData
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.preferredWidth: 1 // equal shares
                hoverEnabled: true
                focusPolicy: Qt.TabFocus

                contentItem: ColumnLayout {
                    spacing: Kirigami.Units.smallSpacing
                    Item { Layout.fillHeight: true }
                    Kirigami.Icon {
                        Layout.alignment: Qt.AlignHCenter
                        implicitWidth: Kirigami.Units.iconSizes.small
                        implicitHeight: implicitWidth
                        source: button.icon.name
                        isMask: true
                        color: Kirigami.Theme.textColor
                    }
                    Label {
                        Layout.fillWidth: true
                        Layout.leftMargin: Kirigami.Units.smallSpacing
                        Layout.rightMargin: Kirigami.Units.smallSpacing
                        horizontalAlignment: Text.AlignHCenter
                        text: button.text
                        font: Kirigami.Theme.smallFont
                    }
                    Item { Layout.fillHeight: true }
                }
                background: Rectangle {
                    radius: strip.radius - 3
                    color: Qt.alpha(Kirigami.Theme.textColor, button.pressed ? 0.18 : button.hovered ? 0.1 : 0)
                    border.width: button.visualFocus ? 2 : 0
                    border.color: Kirigami.Theme.focusColor
                    Behavior on color { ColorAnimation { duration: Kirigami.Units.shortDuration } }
                }
            }
        }
    }
}
