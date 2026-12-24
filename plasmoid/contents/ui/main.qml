// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Layouts
import org.kde.kirigami as Kirigami
import org.kde.plasma.core as PlasmaCore
import org.kde.plasma.plasmoid
import io.github.explor3universe.linuxicloud

PlasmoidItem {
    id: root

    Plasmoid.icon: "folder-cloud"
    Plasmoid.status: Cloud.signedIn || Cloud.state === "approval" ? PlasmaCore.Types.ActiveStatus
                                                                  : PlasmaCore.Types.PassiveStatus

    toolTipMainText: i18nd("linuxicloud", "iCloud Drive")
    toolTipSubText: {
        if (!Cloud.signedIn)
            return i18nd("linuxicloud", "Not signed in");
        if (Cloud.state === "offline")
            return i18nd("linuxicloud", "No connection");
        const active = Cloud.transfers.active;
        if (active > 0) {
            return Cloud.transfers.current.upload ? i18ndp("linuxicloud", "Uploading %1 file", "Uploading %1 files", active)
                                                  : i18ndp("linuxicloud", "Downloading %1 file", "Downloading %1 files", active);
        }
        return Cloud.storageTotal > 0 ? i18ndc("linuxicloud", "used storage of all storage", "%1 of %2",
                                               Cloud.formatSize(Cloud.storageUsed), Cloud.formatSize(Cloud.storageTotal)) : "";
    }

    Plasmoid.contextualActions: [
        PlasmaCore.Action {
            text: i18nd("linuxicloud", "Open folder")
            icon.name: "folder-open"
            visible: Cloud.mounted
            onTriggered: Cloud.open("/")
        },
        PlasmaCore.Action {
            text: i18nd("linuxicloud", "All files")
            icon.name: "view-grid"
            onTriggered: Cloud.openApp()
        }
    ]

    compactRepresentation: MouseArea {
        property bool wasExpanded: false
        hoverEnabled: true
        onPressed: wasExpanded = root.expanded
        onClicked: root.expanded = !wasExpanded

        TrayIcon { anchors.fill: parent }
        DropArea {
            anchors.fill: parent
            keys: ["text/uri-list"]
            enabled: Cloud.signedIn
            onDropped: drop => {
                Cloud.upload(drop.urls);
                drop.accept(Qt.CopyAction);
            }
        }
    }

    fullRepresentation: WidgetView {
        Layout.minimumWidth: Kirigami.Units.gridUnit * 18
        Layout.minimumHeight: Kirigami.Units.gridUnit * 20
        Layout.preferredWidth: implicitWidth
        Layout.preferredHeight: implicitHeight
        Layout.maximumWidth: Kirigami.Units.gridUnit * 34
        Layout.maximumHeight: Kirigami.Units.gridUnit * 48
        shown: root.expanded
        onCloseRequested: root.expanded = false
    }
}
