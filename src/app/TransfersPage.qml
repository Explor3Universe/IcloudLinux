// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Layouts
import QtQuick.Templates as T
import org.kde.kirigami as Kirigami
import io.github.explor3universe.linuxicloud

FocusScope {
    id: page
    focus: true

    PageHeader {
        id: header
        anchors { left: parent.left; right: parent.right; margins: Kirigami.Units.largeSpacing * 3 }
        title: i18nd("linuxicloud", "Transfers")
        PushButton {
            text: i18nd("linuxicloud", "Retry all")
            visible: Cloud.transfers.failed > 1
            onClicked: Cloud.retryFailed()
        }
        PushButton {
            text: i18nd("linuxicloud", "Clear finished")
            visible: list.count > Cloud.transfers.active + Cloud.transfers.failed
            onClicked: Cloud.clearTransfers()
        }
    }
    ListView {
        id: list
        anchors { fill: parent; topMargin: header.height; leftMargin: Kirigami.Units.largeSpacing * 2; rightMargin: Kirigami.Units.largeSpacing * 2 }
        focus: true
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        model: Cloud.transfers
        T.ScrollBar.vertical: ThinScrollBar { }

        delegate: Item {
            id: row
            required property var transferId
            required property bool upload
            required property string transferState
            required property string name
            required property real total
            required property real done
            required property string explanation
            readonly property bool moving: transferState === "running" || transferState === "queued"

            width: ListView.view.width
            height: Kirigami.Units.gridUnit * 3

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: Kirigami.Units.largeSpacing
                anchors.rightMargin: Kirigami.Units.smallSpacing
                spacing: Kirigami.Units.largeSpacing

                Kirigami.Icon {
                    implicitWidth: Kirigami.Units.iconSizes.small
                    implicitHeight: implicitWidth
                    source: row.upload ? "go-up-symbolic" : "go-down-symbolic"
                    isMask: true
                    color: Kirigami.Theme.textColor
                    opacity: row.transferState === "done" ? 0.4 : 1
                }
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    Label { Layout.fillWidth: true; text: row.name; elide: Text.ElideMiddle }
                    Meter {
                        Layout.fillWidth: true
                        visible: row.moving
                        value: row.total > 0 ? row.done / row.total : 0
                    }
                    Label {
                        Layout.fillWidth: true
                        quiet: true
                        visible: !row.moving
                        text: row.transferState === "done" ? Cloud.formatSize(row.total) : row.explanation
                        color: row.transferState === "failed" ? Kirigami.Theme.negativeTextColor : Kirigami.Theme.textColor
                    }
                }
                Label {
                    quiet: true
                    visible: row.moving && row.total > 0
                    text: i18ndc("linuxicloud", "transferred of total size", "%1 of %2", Cloud.formatSize(row.done), Cloud.formatSize(row.total))
                }
                IconButton {
                    icon.name: "view-refresh-symbolic"
                    text: i18nd("linuxicloud", "Try again")
                    visible: row.transferState === "failed" || row.transferState === "waiting"
                    onClicked: Cloud.retryTransfer(row.transferId)
                }
                IconButton {
                    icon.name: "window-close-symbolic"
                    text: row.transferState === "done" || row.transferState === "failed" ? i18nd("linuxicloud", "Remove from the list") : i18nd("linuxicloud", "Cancel")
                    onClicked: Cloud.cancelTransfer(row.transferId)
                }
            }
        }
    }
    Label {
        anchors.centerIn: list
        visible: list.count === 0
        quiet: true
        font: Kirigami.Theme.defaultFont
        text: i18nd("linuxicloud", "Nothing is being transferred.")
    }
}
