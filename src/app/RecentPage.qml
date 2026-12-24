// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Templates as T
import org.kde.kirigami as Kirigami
import io.github.explor3universe.linuxicloud

FocusScope {
    id: page
    focus: true

    PageHeader {
        id: header
        anchors { left: parent.left; right: parent.right; margins: Kirigami.Units.largeSpacing * 3 }
        title: i18nd("linuxicloud", "Recent")
    }
    ListView {
        id: list
        anchors { fill: parent; topMargin: header.height; leftMargin: Kirigami.Units.largeSpacing * 2; rightMargin: Kirigami.Units.largeSpacing * 2 }
        focus: true
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        model: RecentModel { id: recent; limit: 60; active: page.enabled }
        T.ScrollBar.vertical: ThinScrollBar { }
        displaced: Transition { NumberAnimation { property: "y"; duration: 220; easing.type: Easing.OutCubic } }

        delegate: RowButton {
            required property string name
            required property string path
            required property string fileIcon
            required property real modified
            readonly property string folder: path.slice(1, path.lastIndexOf("/")).replace(/\//g, " / ")
            width: ListView.view.width
            iconName: fileIcon
            title: name
            detail: folder || i18nd("linuxicloud", "iCloud Drive")
            note: Cloud.formatAge(modified, Cloud.minute)
            onClicked: Cloud.open(path)
        }
    }
    EmptyHint {
        anchors.fill: list
        model: recent
        text: i18nd("linuxicloud", "Files you add or change show up here.")
    }
}
