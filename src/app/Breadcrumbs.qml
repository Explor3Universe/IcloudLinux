// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Templates as T
import org.kde.kirigami as Kirigami
import io.github.explor3universe.linuxicloud

// The way to the folder on the screen. Too long a way loses its beginning.
Item {
    id: crumbs

    property var trail: []
    signal chosen(int level)

    implicitHeight: Kirigami.Units.gridUnit * 2
    clip: true

    // Stands for what does not fit, and leads to the top.
    IconButton {
        id: more
        anchors.verticalCenter: parent.verticalCenter
        visible: row.width > crumbs.width
        icon.name: "go-home-symbolic"
        text: crumbs.trail[0]?.name ?? ""
        z: 1
        onClicked: crumbs.chosen(0)
        Rectangle {
            anchors.fill: parent
            z: -1
            color: Kirigami.Theme.backgroundColor
        }
    }
    Row {
        id: row
        anchors.verticalCenter: parent.verticalCenter
        x: Math.min(0, crumbs.width - width)

        Repeater {
            model: crumbs.trail
            Row {
                id: crumb
                required property var modelData
                required property int index
                readonly property bool last: index === crumbs.trail.length - 1

                Kirigami.Icon {
                    anchors.verticalCenter: parent.verticalCenter
                    width: Kirigami.Units.iconSizes.small
                    height: width
                    source: "go-next-symbolic"
                    isMask: true
                    color: Kirigami.Theme.textColor
                    opacity: 0.4
                    visible: crumb.index > 0
                }
                T.AbstractButton {
                    implicitWidth: Math.min(name.implicitWidth, Kirigami.Units.gridUnit * 14) + Kirigami.Units.largeSpacing * 2
                    implicitHeight: Kirigami.Units.gridUnit * 1.8
                    hoverEnabled: true
                    focusPolicy: crumb.last ? Qt.NoFocus : Qt.TabFocus
                    text: crumb.modelData.name
                    onClicked: if (!crumb.last) crumbs.chosen(crumb.index)
                    contentItem: Label {
                        id: name
                        horizontalAlignment: Text.AlignHCenter
                        text: crumb.modelData.name
                        elide: Text.ElideMiddle
                        font.weight: crumb.last ? Font.DemiBold : Font.Normal
                        opacity: crumb.last ? 1 : 0.7
                    }
                    background: Rectangle {
                        radius: Kirigami.Units.cornerRadius * 1.6
                        color: Qt.alpha(Kirigami.Theme.textColor, crumb.last ? 0 : parent.pressed ? 0.16 : parent.hovered ? 0.08 : 0)
                        border.width: parent.visualFocus ? 2 : 0
                        border.color: Kirigami.Theme.focusColor
                    }
                }
            }
        }
    }
}
