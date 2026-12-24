// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import org.kde.kirigami as Kirigami

// Announces where a file will go if it is dropped now.
Item {
    id: hint

    property bool shown: false
    property string folderName
    property bool cover: true // or just a frame, where the content still matters

    opacity: shown ? 1 : 0
    visible: opacity > 0
    Behavior on opacity { NumberAnimation { duration: Kirigami.Units.shortDuration } }

    Rectangle {
        anchors.fill: parent
        radius: Kirigami.Units.cornerRadius * 2
        color: hint.cover ? Qt.alpha(Kirigami.Theme.backgroundColor, 0.94) : "transparent"
        border.width: 2
        border.color: Qt.alpha(Kirigami.Theme.textColor, 0.5)
    }
    Rectangle {
        anchors.centerIn: hint.cover ? parent : undefined
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: hint.cover ? undefined : parent.bottom
        anchors.bottomMargin: Kirigami.Units.gridUnit
        width: column.width + Kirigami.Units.gridUnit * 2
        height: column.height + Kirigami.Units.gridUnit
        radius: Kirigami.Units.cornerRadius * 2
        color: hint.cover ? "transparent" : Kirigami.Theme.textColor

        Column {
            id: column
            anchors.centerIn: parent
            width: Math.min(hint.width - Kirigami.Units.gridUnit * 4, Math.max(label.implicitWidth, Kirigami.Units.gridUnit * 5))
            spacing: Kirigami.Units.largeSpacing
            CloudGlyph {
                anchors.horizontalCenter: parent.horizontalCenter
                width: Kirigami.Units.gridUnit * 5
                height: width * 0.66
                visible: hint.cover
                level: hint.shown ? 1 : 0
            }
            Label {
                id: label
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
                color: hint.cover ? Kirigami.Theme.textColor : Kirigami.Theme.backgroundColor
                text: i18nd("linuxicloud", "Drop to upload to \"%1\"", hint.folderName)
            }
        }
    }
}
