// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Layouts
import org.kde.kirigami as Kirigami
import io.github.explor3universe.linuxicloud

Rectangle {
    id: sidebar

    property string page
    signal chosen(string page)

    color: Qt.alpha(Kirigami.Theme.textColor, 0.035)

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: Kirigami.Units.largeSpacing
        spacing: 2

        Repeater {
            model: [
                { page: "files", icon: "folder-cloud", title: i18nd("linuxicloud", "iCloud Drive") },
                { page: "recent", icon: "document-open-recent", title: i18nd("linuxicloud", "Recent") },
                { page: "transfers", icon: "folder-download", title: i18nd("linuxicloud", "Transfers") },
                { page: "trash", icon: "user-trash", title: i18nd("linuxicloud", "Recently deleted") }
            ]
            RowButton {
                required property var modelData
                Layout.fillWidth: true
                iconName: modelData.icon
                title: modelData.title
                chosen: sidebar.page === modelData.page
                onClicked: sidebar.chosen(modelData.page)
            }
        }
        Item { Layout.fillHeight: true }

        TransferStatus {
            Layout.fillWidth: true
            onClicked: sidebar.chosen("transfers")
        }
        RowButton {
            Layout.fillWidth: true
            implicitHeight: Kirigami.Units.gridUnit * 3
            chosen: sidebar.page === "settings"
            title: i18nd("linuxicloud", "Storage and settings")
            onClicked: sidebar.chosen("settings")
            contentItem: RowLayout {
                spacing: Kirigami.Units.largeSpacing
                CloudGlyph {
                    Layout.preferredWidth: Kirigami.Units.gridUnit * 2
                    Layout.preferredHeight: width * 0.66
                    level: Cloud.storageTotal > 0 ? Cloud.storageUsed / Cloud.storageTotal : 0
                }
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 0
                    Label {
                        Layout.fillWidth: true
                        text: Cloud.state !== "online" ? i18nd("linuxicloud", "No connection") : Cloud.accountName
                    }
                    Label {
                        Layout.fillWidth: true
                        quiet: true
                        visible: Cloud.storageTotal > 0
                        text: i18ndc("linuxicloud", "used storage of all storage", "%1 of %2",
                                     Cloud.formatSize(Cloud.storageUsed), Cloud.formatSize(Cloud.storageTotal))
                    }
                }
            }
        }
    }
}
