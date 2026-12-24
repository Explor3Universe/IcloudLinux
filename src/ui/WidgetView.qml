// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Dialogs
import QtQuick.Layouts
import QtQuick.Templates as T
import org.kde.kirigami as Kirigami

// The popup in the system tray: how full the drive is, what is moving, and the
// files one is most likely to want.
Item {
    id: view

    property bool shown: true // nothing is fetched for a closed popup
    signal closeRequested()

    readonly property int gu: Kirigami.Units.gridUnit
    readonly property real fullness: Cloud.storageTotal > 0 ? Cloud.storageUsed / Cloud.storageTotal : 0

    implicitWidth: gu * 21
    implicitHeight: gu * 28

    onShownChanged: {
        if (shown && Cloud.signedIn)
            Cloud.refreshStorage();
    }

    SignInPane {
        anchors.fill: parent
        shown: view.shown
        opacity: Cloud.signedIn ? 0 : 1
        visible: opacity > 0
        Behavior on opacity { NumberAnimation { duration: Kirigami.Units.longDuration } }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: Kirigami.Units.largeSpacing
        spacing: Kirigami.Units.largeSpacing
        opacity: Cloud.signedIn ? 1 : 0
        visible: opacity > 0
        Behavior on opacity { NumberAnimation { duration: Kirigami.Units.longDuration } }

        RowLayout {
            Layout.fillWidth: true
            Layout.margins: Kirigami.Units.largeSpacing
            Layout.bottomMargin: Kirigami.Units.smallSpacing
            spacing: view.gu

            CloudGlyph {
                Layout.preferredWidth: view.gu * 5
                Layout.preferredHeight: width * 0.66
                level: view.fullness
                ink: view.fullness > 0.95 ? Kirigami.Theme.negativeTextColor : Kirigami.Theme.textColor
            }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 0
                Label {
                    Layout.fillWidth: true
                    text: i18nd("linuxicloud", "iCloud Drive")
                    font.pixelSize: Math.round(view.gu * 0.95)
                    font.weight: Font.DemiBold
                }
                Label {
                    Layout.fillWidth: true
                    quiet: true
                    text: Cloud.state !== "online" ? i18nd("linuxicloud", "No connection")
                        : Cloud.storageTotal > 0 ? i18ndc("linuxicloud", "used storage of all storage", "%1 of %2",
                                                          Cloud.formatSize(Cloud.storageUsed), Cloud.formatSize(Cloud.storageTotal))
                        : Cloud.email
                }
            }
            IconButton {
                Layout.alignment: Qt.AlignTop
                icon.name: "configure-symbolic"
                text: i18nd("linuxicloud", "Settings")
                onClicked: {
                    Cloud.openApp("settings");
                    view.closeRequested();
                }
            }
        }

        ActionStrip {
            Layout.fillWidth: true
            actions: [
                T.Action {
                    text: i18nd("linuxicloud", "Open folder")
                    icon.name: "folder-open-symbolic"
                    enabled: Cloud.mounted
                    onTriggered: if (Cloud.open("/")) view.closeRequested()
                },
                T.Action {
                    text: i18nd("linuxicloud", "Upload")
                    icon.name: "go-up-symbolic"
                    onTriggered: files.open()
                },
                T.Action {
                    text: i18nd("linuxicloud", "All files")
                    icon.name: "view-grid-symbolic"
                    onTriggered: { Cloud.openApp(); view.closeRequested(); }
                }
            ]
        }

        TransferStatus {
            Layout.fillWidth: true
            onClicked: { Cloud.openApp("transfers"); view.closeRequested(); }
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

            ListView {
                id: list
                anchors.fill: parent
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                keyNavigationEnabled: true
                model: RecentModel {
                    id: recent
                    active: view.shown
                    limit: 15
                }
                opacity: recent.ready ? 1 : 0
                Behavior on opacity { NumberAnimation { duration: Kirigami.Units.longDuration } }

                delegate: RowButton {
                    id: file
                    required property string name
                    required property string path
                    required property string fileIcon
                    required property real modified
                    required property bool pending
                    required property int index

                    width: ListView.view.width
                    iconName: fileIcon
                    title: name
                    note: pending ? i18nd("linuxicloud", "uploading") : Cloud.formatAge(modified, Cloud.minute)
                    onClicked: if (Cloud.open(path)) view.closeRequested()

                    Drag.dragType: Drag.Automatic
                    Drag.supportedActions: Qt.CopyAction
                    Drag.mimeData: ({ "text/uri-list": Cloud.url(path) })
                    Drag.active: dragger.active
                    DragHandler { id: dragger; target: null; enabled: Cloud.mounted }
                }

                displaced: Transition { NumberAnimation { property: "y"; duration: Kirigami.Units.longDuration; easing.type: Easing.OutCubic } }
                move: Transition { NumberAnimation { property: "y"; duration: Kirigami.Units.longDuration; easing.type: Easing.OutCubic } }

                T.ScrollBar.vertical: ThinScrollBar { }
            }
            Label {
                anchors.centerIn: parent
                width: parent.width - view.gu * 2
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
                quiet: true
                visible: recent.count === 0 && (recent.ready || recent.error.length > 0)
                text: recent.error || i18nd("linuxicloud", "No files yet. Drop one here to upload it.")
            }
        }
    }

    UploadTarget {
        id: target
        anchors.fill: parent
        enabled: Cloud.signedIn
    }
    DropHint {
        anchors.fill: parent
        anchors.margins: Kirigami.Units.smallSpacing
        shown: target.containsDrag
        folderName: target.folderName
    }
    Toast {
        anchors { horizontalCenter: parent.horizontalCenter; bottom: parent.bottom; bottomMargin: view.gu }
    }

    FileDialog {
        id: files
        fileMode: FileDialog.OpenFiles
        title: i18nd("linuxicloud", "Upload to iCloud Drive")
        acceptLabel: i18nd("linuxicloud", "Upload")
        onAccepted: Cloud.upload(selectedFiles)
    }
}
