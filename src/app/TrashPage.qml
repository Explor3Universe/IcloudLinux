// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Templates as T
import org.kde.kirigami as Kirigami
import io.github.explor3universe.linuxicloud

FocusScope {
    id: page
    focus: true

    // What is asked about: ids, and the words for it.
    property var doomed: []

    PageHeader {
        id: header
        anchors { left: parent.left; right: parent.right; margins: Kirigami.Units.largeSpacing * 3 }
        title: i18nd("linuxicloud", "Recently deleted")
        PushButton {
            text: i18nd("linuxicloud", "Erase all…")
            visible: trash.count > 0
            onClicked: {
                const ids = [];
                for (let row = 0; row < trash.count; ++row)
                    ids.push(trash.get(row).id);
                page.doomed = ids;
                confirmation.subtitle = i18ndp("linuxicloud", "%1 item will be erased from iCloud and all your devices. This cannot be undone.",
                                               "%1 items will be erased from iCloud and all your devices. This cannot be undone.", ids.length);
                confirmation.open();
            }
        }
    }
    ListView {
        id: list
        anchors { fill: parent; topMargin: header.height; leftMargin: Kirigami.Units.largeSpacing * 2; rightMargin: Kirigami.Units.largeSpacing * 2 }
        focus: true
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        model: TrashModel { id: trash }
        T.ScrollBar.vertical: ThinScrollBar { }
        displaced: Transition { NumberAnimation { property: "y"; duration: 220; easing.type: Easing.OutCubic } }

        delegate: RowButton {
            id: row
            required property string itemId
            required property string name
            required property string fileIcon
            required property string restorePath
            required property real expires
            property bool leaving: false

            width: ListView.view.width
            iconName: fileIcon
            title: name
            detail: restorePath.includes("/") ? restorePath.slice(0, restorePath.lastIndexOf("/")).replace(/\//g, " / ")
                                              : i18nd("linuxicloud", "iCloud Drive")
            note: Cloud.formatDaysLeft(expires, Cloud.minute)
            opacity: leaving ? 0.4 : 1
            enabled: !leaving

            IconButton {
                icon.name: "edit-undo-symbolic"
                text: i18nd("linuxicloud", "Put back")
                onClicked: { row.leaving = true; Cloud.restore([row.itemId]); }
            }
            IconButton {
                icon.name: "edit-delete-symbolic"
                text: i18nd("linuxicloud", "Erase…")
                onClicked: {
                    page.doomed = [row.itemId];
                    confirmation.subtitle = i18nd("linuxicloud", "\"%1\" will be erased from iCloud and all your devices. This cannot be undone.", row.name);
                    confirmation.open();
                }
            }
            Connections {
                target: Cloud
                function onFailed() { row.leaving = false; }
            }
        }
    }
    EmptyHint {
        anchors.fill: list
        model: trash
        text: i18nd("linuxicloud", "Nothing here. Deleted files stay for 30 days.")
    }

    Kirigami.PromptDialog {
        id: confirmation
        title: i18nd("linuxicloud", "Erase for good?")
        standardButtons: Kirigami.Dialog.Cancel
        customFooterActions: Kirigami.Action {
            text: i18nd("linuxicloud", "Erase")
            icon.name: "edit-delete"
            onTriggered: { Cloud.erase(page.doomed); confirmation.close(); }
        }
    }
}
