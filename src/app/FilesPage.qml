// SPDX-License-Identifier: GPL-3.0-or-later
import QtCore
import QtQuick
import QtQuick.Controls as QQC2
import QtQuick.Dialogs
import QtQuick.Layouts
import org.kde.kirigami as Kirigami
import io.github.explor3universe.linuxicloud

FocusScope {
    id: page
    focus: true

    readonly property int gu: Kirigami.Units.gridUnit

    // ── Where we are ────────────────────────────────────────────────
    property var trail: [{ id: "", name: i18nd("linuxicloud", "iCloud Drive") }]
    property var history: [trail]
    property int position: 0
    readonly property var here: trail[trail.length - 1]

    function visit(next, direction) {
        history = history.slice(0, position + 1).concat([next]);
        position = history.length - 1;
        show(next, direction);
    }
    function show(next, direction) {
        trail = next;
        view.leave(direction);
        selection.clear();
        folderModel.folder = here.id;
        search.text = "";
    }
    function go(step) {
        const target = position + step;
        if (target < 0 || target >= history.length)
            return;
        position = target;
        show(history[target], step);
    }
    function up(level) {
        if (level >= 0 && level < trail.length - 1)
            visit(trail.slice(0, level + 1), -1);
    }
    function open(entry) {
        if (entry.folder)
            visit(trail.concat([{ id: entry.id, name: entry.name }]), 1);
        else
            Cloud.open(entry.path);
    }

    FolderModel { id: folderModel }
    Selection { id: selection; model: folderModel }

    Settings {
        id: look
        category: "files"
        property bool grid: true
        property int sortBy: FolderModel.ByName
    }
    Binding { target: folderModel; property: "sortBy"; value: look.sortBy }

    // ── What one can do ─────────────────────────────────────────────
    function trashSelected() {
        const ids = selection.entries().filter(entry => !entry.library).map(entry => entry.id);
        if (ids.length > 0)
            Cloud.trash(ids);
        selection.clear();
    }
    function renameSelected() {
        const entries = selection.entries();
        if (entries.length === 1 && !entries[0].library)
            nameDialog.ask(entries[0].id, entries[0].name);
    }

    Keys.onPressed: event => {
        const alt = event.modifiers & Qt.AltModifier;
        event.accepted = true;
        if (event.matches(StandardKey.SelectAll)) selection.all();
        else if (event.matches(StandardKey.Find)) search.forceActiveFocus();
        else if (event.matches(StandardKey.Refresh)) folderModel.refresh();
        else if (event.key === Qt.Key_Delete) trashSelected();
        else if (event.key === Qt.Key_F2) renameSelected();
        else if (event.key === Qt.Key_Escape) selection.clear();
        else if (event.key === Qt.Key_Backspace || (alt && event.key === Qt.Key_Up)) up(trail.length - 2);
        else if (event.key === Qt.Key_Back || (alt && event.key === Qt.Key_Left)) go(-1);
        else if (event.key === Qt.Key_Forward || (alt && event.key === Qt.Key_Right)) go(1);
        else event.accepted = false;
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.leftMargin: Kirigami.Units.largeSpacing * 2
        anchors.rightMargin: Kirigami.Units.largeSpacing * 2
        spacing: 0

        RowLayout {
            Layout.fillWidth: true
            Layout.preferredHeight: page.gu * 3.4
            spacing: Kirigami.Units.smallSpacing

            IconButton {
                icon.name: "go-previous-symbolic"
                text: i18nd("linuxicloud", "Back")
                enabled: page.position > 0
                onClicked: page.go(-1)
            }
            IconButton {
                icon.name: "go-next-symbolic"
                text: i18nd("linuxicloud", "Forward")
                enabled: page.position < page.history.length - 1
                onClicked: page.go(1)
            }
            Breadcrumbs {
                Layout.fillWidth: true
                Layout.minimumWidth: page.gu * 6
                Layout.leftMargin: Kirigami.Units.smallSpacing
                trail: page.trail
                onChosen: level => page.up(level)
            }
            Kirigami.SearchField {
                id: search
                Layout.preferredWidth: page.gu * (activeFocus || text.length > 0 ? 11 : 8)
                placeholderText: i18nd("linuxicloud", "Filter")
                autoAccept: false
                onTextChanged: folderModel.filter = text
                Keys.onEscapePressed: { text = ""; view.forceActiveFocus(); }
                Behavior on Layout.preferredWidth { NumberAnimation { duration: Kirigami.Units.shortDuration } }
            }
            IconButton {
                icon.name: look.grid ? "view-list-details-symbolic" : "view-grid-symbolic"
                text: look.grid ? i18nd("linuxicloud", "Show as a list") : i18nd("linuxicloud", "Show as icons")
                onClicked: look.grid = !look.grid
            }
            IconButton {
                icon.name: "folder-new-symbolic"
                text: i18nd("linuxicloud", "New folder")
                onClicked: nameDialog.ask("", "")
            }
            PushButton {
                Layout.leftMargin: Kirigami.Units.smallSpacing
                primary: true
                text: i18nd("linuxicloud", "Upload")
                onClicked: uploadDialog.open()
            }
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

            UploadTarget { // below the folders, which take files of their own
                id: target
                anchors.fill: parent
                folder: page.here.id
                folderName: page.here.name
            }
            EntryView {
                id: view
                anchors.fill: parent
                focus: true
                model: folderModel
                selection: selection
                grid: look.grid
                sortBy: look.sortBy
                onSortRequested: order => look.sortBy = order
                onOpened: entry => page.open(entry)
                onMenuRequested: menu.popup()
                onPlaceMenuRequested: placeMenu.popup()
                bottomSpace: bar.visible ? bar.height + Kirigami.Units.largeSpacing * 2 : 0
            }
            EmptyHint {
                anchors.fill: parent
                model: folderModel
                text: folderModel.filter.length > 0 ? i18nd("linuxicloud", "Nothing here has \"%1\" in its name.", folderModel.filter)
                                                    : i18nd("linuxicloud", "This folder is empty. Drop files here to upload them.")
            }
            DropHint {
                anchors.fill: parent
                shown: target.containsDrag
                folderName: target.folderName
                cover: false
            }

            // Says what is selected and what can be done with it.
            Rectangle {
                id: bar
                anchors { horizontalCenter: parent.horizontalCenter; bottom: parent.bottom }
                anchors.bottomMargin: selection.count > 0 ? Kirigami.Units.largeSpacing * 2 : -height
                width: Math.min(parent.width, content.implicitWidth + Kirigami.Units.largeSpacing * 3)
                height: page.gu * 2.6
                radius: Kirigami.Units.cornerRadius * 2.4
                color: Qt.tint(Kirigami.Theme.backgroundColor, Qt.alpha(Kirigami.Theme.textColor, 0.12))
                border.width: 1
                border.color: Qt.alpha(Kirigami.Theme.textColor, 0.12)
                opacity: selection.count > 0 ? 1 : 0
                visible: opacity > 0
                Behavior on anchors.bottomMargin { NumberAnimation { duration: Kirigami.Units.longDuration; easing.type: Easing.OutCubic } }
                Behavior on opacity { NumberAnimation { duration: Kirigami.Units.longDuration } }

                RowLayout {
                    id: content
                    anchors.fill: parent
                    anchors.leftMargin: Kirigami.Units.largeSpacing * 2
                    anchors.rightMargin: Kirigami.Units.largeSpacing
                    spacing: Kirigami.Units.smallSpacing
                    Label {
                        Layout.fillWidth: true
                        Layout.rightMargin: page.gu
                        text: selection.summary
                    }
                    IconButton {
                        icon.name: "edit-rename-symbolic"
                        text: i18nd("linuxicloud", "Rename")
                        visible: selection.count === 1 && selection.editable
                        onClicked: page.renameSelected()
                    }
                    IconButton {
                        icon.name: "download-symbolic"
                        text: i18nd("linuxicloud", "Download")
                        onClicked: downloadDialog.open()
                    }
                    IconButton {
                        icon.name: "user-trash-symbolic"
                        text: i18nd("linuxicloud", "Delete")
                        visible: selection.editable
                        onClicked: page.trashSelected()
                    }
                }
            }
        }
    }

    QQC2.Menu {
        id: menu
        QQC2.MenuItem {
            text: i18nd("linuxicloud", "Open")
            icon.name: "document-open"
            enabled: selection.count === 1
            onTriggered: page.open(selection.entries()[0])
        }
        QQC2.MenuItem {
            text: i18nd("linuxicloud", "Download…")
            icon.name: "download"
            onTriggered: downloadDialog.open()
        }
        QQC2.MenuItem {
            text: i18nd("linuxicloud", "Rename…")
            icon.name: "edit-rename"
            enabled: selection.count === 1 && selection.editable
            onTriggered: page.renameSelected()
        }
        QQC2.MenuSeparator { }
        QQC2.MenuItem {
            text: i18nd("linuxicloud", "Delete")
            icon.name: "user-trash"
            enabled: selection.editable
            onTriggered: page.trashSelected()
        }
    }
    QQC2.Menu { // beside the files
        id: placeMenu
        QQC2.MenuItem {
            text: i18nd("linuxicloud", "New folder")
            icon.name: "folder-new"
            onTriggered: nameDialog.ask("", "")
        }
        QQC2.MenuItem {
            text: i18nd("linuxicloud", "Upload")
            icon.name: "go-up"
            onTriggered: uploadDialog.open()
        }
        QQC2.MenuItem {
            text: i18nd("linuxicloud", "Refresh")
            icon.name: "view-refresh"
            onTriggered: folderModel.refresh()
        }
    }

    Kirigami.PromptDialog {
        id: nameDialog
        property string target // id, empty for a new folder

        function ask(id, name) {
            target = id;
            field.text = name;
            open();
            field.forceActiveFocus();
            const dot = name.lastIndexOf(".");
            field.select(0, dot > 0 ? dot : name.length); // the extension usually stays
        }

        title: target ? i18nd("linuxicloud", "Rename") : i18nd("linuxicloud", "New folder")
        standardButtons: Kirigami.Dialog.Ok | Kirigami.Dialog.Cancel
        onAccepted: {
            const name = field.text.trim();
            if (name.length === 0)
                return;
            if (target)
                Cloud.rename(target, name);
            else
                Cloud.createFolder(page.here.id, name);
        }
        QQC2.TextField {
            id: field
            placeholderText: i18nd("linuxicloud", "Name")
            onAccepted: nameDialog.accept()
        }
    }
    FileDialog {
        id: uploadDialog
        fileMode: FileDialog.OpenFiles
        title: i18nd("linuxicloud", "Upload to \"%1\"", page.here.name)
        acceptLabel: i18nd("linuxicloud", "Upload")
        onAccepted: Cloud.upload(selectedFiles, page.here.id)
    }
    FolderDialog {
        id: downloadDialog
        title: i18nd("linuxicloud", "Download to")
        acceptLabel: i18nd("linuxicloud", "Download")
        currentFolder: StandardPaths.writableLocation(StandardPaths.DownloadLocation)
        onAccepted: {
            Cloud.download(selection.entries().map(entry => entry.id), selectedFolder);
            selection.clear();
        }
    }
}
