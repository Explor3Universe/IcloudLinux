// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Layouts
import QtQuick.Templates as T
import org.kde.kirigami as Kirigami

// A line in a list: icon, name, something short on the right.
T.ItemDelegate {
    id: row

    property string iconName
    property string title
    property string detail // below the title
    property string note // on the right
    property bool chosen: false
    property color noteColor: Kirigami.Theme.textColor
    default property alias trailing: extras.data

    implicitHeight: Math.round(Kirigami.Units.gridUnit * (detail.length > 0 ? 2.7 : 2.1))
    leftPadding: Kirigami.Units.largeSpacing
    rightPadding: Kirigami.Units.largeSpacing
    hoverEnabled: true
    focusPolicy: Qt.TabFocus

    // In a list the arrow keys lead here, and Enter means the same as a click.
    readonly property bool marked: activeFocus && focusReason !== Qt.MouseFocusReason
    Keys.onReturnPressed: clicked()
    Keys.onEnterPressed: clicked()

    Accessible.name: title

    contentItem: RowLayout {
        spacing: Kirigami.Units.largeSpacing
        Kirigami.Icon {
            Layout.preferredWidth: Kirigami.Units.iconSizes.smallMedium
            Layout.preferredHeight: Kirigami.Units.iconSizes.smallMedium
            source: row.iconName
            visible: row.iconName.length > 0
            animated: false
        }
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 0
            Label {
                Layout.fillWidth: true
                text: row.title
                elide: Text.ElideMiddle
            }
            Label {
                Layout.fillWidth: true
                quiet: true
                text: row.detail
                visible: text.length > 0
            }
        }
        Label {
            quiet: true
            text: row.note
            color: row.noteColor
            visible: text.length > 0
        }
        RowLayout {
            id: extras
            spacing: 0
            visible: children.length > 0
        }
    }
    background: Rectangle {
        radius: Kirigami.Units.cornerRadius * 1.6
        color: Qt.alpha(Kirigami.Theme.textColor,
                        row.pressed ? 0.16 : row.chosen ? 0.13 : row.hovered ? 0.08 : 0)
        border.width: row.marked ? 2 : 0
        border.color: Kirigami.Theme.focusColor
        Behavior on color { ColorAnimation { duration: Kirigami.Units.shortDuration } }
    }
}
