// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls as QQC2
import QtQuick.Layouts
import QtQuick.Templates as T
import org.kde.kirigami as Kirigami
import io.github.explor3universe.linuxicloud

FocusScope {
    id: page
    focus: true

    readonly property int gu: Kirigami.Units.gridUnit
    onEnabledChanged: if (enabled) Cloud.refreshStorage()

    component Setting: RowLayout {
        id: setting
        property string title
        property string detail
        Layout.fillWidth: true
        Layout.topMargin: Kirigami.Units.largeSpacing
        Layout.bottomMargin: Kirigami.Units.largeSpacing
        spacing: page.gu
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 2
            Label { Layout.fillWidth: true; text: setting.title; wrapMode: Text.Wrap }
            Label { Layout.fillWidth: true; quiet: true; text: setting.detail; wrapMode: Text.Wrap; visible: text.length > 0 }
        }
    }

    Flickable {
        anchors.fill: parent
        contentHeight: column.implicitHeight + page.gu * 3
        boundsBehavior: Flickable.StopAtBounds
        clip: true
        T.ScrollBar.vertical: ThinScrollBar { }

        ColumnLayout {
            id: column
            x: Kirigami.Units.largeSpacing * 3
            width: Math.min(parent.width - x * 2, page.gu * 34)
            spacing: 0

            PageHeader { Layout.fillWidth: true; Layout.preferredHeight: height; title: i18nd("linuxicloud", "Storage") }
            RowLayout {
                Layout.fillWidth: true
                Layout.bottomMargin: page.gu
                spacing: page.gu * 1.5

                CloudGlyph {
                    Layout.preferredWidth: page.gu * 9
                    Layout.preferredHeight: width * 0.66
                    Layout.alignment: Qt.AlignTop
                    level: Cloud.storageTotal > 0 ? Cloud.storageUsed / Cloud.storageTotal : 0
                }
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    Label {
                        Layout.fillWidth: true
                        Layout.bottomMargin: Kirigami.Units.smallSpacing
                        text: i18nd("linuxicloud", "%1 of %2 used", Cloud.formatSize(Cloud.storageUsed), Cloud.formatSize(Cloud.storageTotal))
                    }
                    Repeater {
                        model: Cloud.storageParts
                        RowLayout {
                            id: part
                            required property var modelData
                            Layout.fillWidth: true
                            spacing: Kirigami.Units.largeSpacing
                            Label { Layout.preferredWidth: page.gu * 7; quiet: true; text: part.modelData.label }
                            Meter {
                                Layout.fillWidth: true
                                color: "transparent"
                                // Compared with each other, so against the largest.
                                value: part.modelData.bytes / Cloud.storageParts[0].bytes
                            }
                            Label {
                                Layout.preferredWidth: page.gu * 4
                                horizontalAlignment: Text.AlignRight
                                quiet: true
                                text: Cloud.formatSize(part.modelData.bytes)
                            }
                        }
                    }
                }
            }

            PageHeader { Layout.fillWidth: true; Layout.preferredHeight: height; title: i18nd("linuxicloud", "Settings") }
            Setting {
                title: i18nd("linuxicloud", "iCloud folder on this computer")
                detail: Cloud.mounted ? i18nd("linuxicloud", "At %1, for every program. Files are fetched when they are opened.", Cloud.mountPoint)
                                      : i18nd("linuxicloud", "Without it, files cannot be opened, only downloaded.")
                QQC2.Switch {
                    checked: Cloud.mountEnabled
                    onToggled: Cloud.mountEnabled = checked
                    Accessible.name: parent.title
                }
            }
            Label {
                Layout.fillWidth: true
                visible: Cloud.mountEnabled && !Cloud.mounted && text.length > 0
                text: Cloud.problem
                color: Kirigami.Theme.negativeTextColor
                wrapMode: Text.Wrap
            }
            Setting {
                title: i18nd("linuxicloud", "Start when I log in")
                detail: i18nd("linuxicloud", "Otherwise iCloud Drive starts with the widget or this window.")
                QQC2.Switch {
                    checked: Cloud.autostart
                    onToggled: Cloud.autostart = checked
                    Accessible.name: parent.title
                }
            }
            Setting {
                title: i18nd("linuxicloud", "Keep opened files for next time")
                detail: Cloud.cacheUsed > 0 ? i18nd("linuxicloud", "%1 in use. The oldest make room for new ones.", Cloud.formatSize(Cloud.cacheUsed))
                                            : i18nd("linuxicloud", "Opened files are kept here, so that they open at once next time.")
                PushButton {
                    text: i18nd("linuxicloud", "Clear")
                    enabled: Cloud.cacheUsed > 0
                    onClicked: Cloud.clearCache()
                }
                QQC2.ComboBox {
                    readonly property var limits: [512, 1024, 2048, 5120, 10240, 20480].map(size => size * 1024 * 1024)
                    model: limits.map(size => i18ndc("linuxicloud", "cache size", "Up to %1", Cloud.formatSize(size)))
                    currentIndex: limits.indexOf(Cloud.cacheLimit)
                    displayText: i18ndc("linuxicloud", "cache size", "Up to %1", Cloud.formatSize(Cloud.cacheLimit))
                    onActivated: index => Cloud.cacheLimit = limits[index]
                    Accessible.name: parent.title
                }
            }
            Setting {
                title: Cloud.accountName
                detail: Cloud.email
                PushButton {
                    text: i18nd("linuxicloud", "Sign out…")
                    onClicked: farewell.open()
                }
            }
        }
    }

    Kirigami.PromptDialog {
        id: farewell
        title: i18nd("linuxicloud", "Sign out of iCloud?")
        subtitle: Cloud.transfers.active + Cloud.transfers.failed > 0
            ? i18nd("linuxicloud", "Some files have not been uploaded yet. They are kept on this computer until you sign in again.")
            : i18nd("linuxicloud", "The files stay in iCloud. The folder on this computer disappears until you sign in again.")
        standardButtons: Kirigami.Dialog.Cancel
        customFooterActions: Kirigami.Action {
            text: i18nd("linuxicloud", "Sign out")
            icon.name: "system-log-out"
            onTriggered: { farewell.close(); Cloud.signOut(); }
        }
    }
}
