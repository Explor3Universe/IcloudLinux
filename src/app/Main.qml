// SPDX-License-Identifier: GPL-3.0-or-later
import QtCore
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import org.kde.kirigami as Kirigami
import io.github.explor3universe.linuxicloud

QQC2.ApplicationWindow {
    id: window

    property string page: "files"
    readonly property int gu: Kirigami.Units.gridUnit

    title: i18nd("linuxicloud", "iCloud Drive")
    width: gu * 52
    height: gu * 34
    minimumWidth: gu * 44
    minimumHeight: gu * 22
    visible: true
    color: Kirigami.Theme.backgroundColor

    Settings {
        property alias width: window.width
        property alias height: window.height
    }

    SignInPane {
        anchors.fill: parent
        opacity: Cloud.signedIn ? 0 : 1
        visible: opacity > 0
        Behavior on opacity { NumberAnimation { duration: Kirigami.Units.longDuration } }
    }

    RowLayout {
        anchors.fill: parent
        spacing: 0
        opacity: Cloud.signedIn ? 1 : 0
        visible: opacity > 0
        Behavior on opacity { NumberAnimation { duration: Kirigami.Units.longDuration } }

        Sidebar {
            Layout.fillHeight: true
            Layout.preferredWidth: window.gu * 13
            page: window.page
            onChosen: page => window.page = page
        }
        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

            // Pages stay as they are while another one is in front.
            Repeater {
                model: [
                    { name: "files", source: "FilesPage.qml" },
                    { name: "recent", source: "RecentPage.qml" },
                    { name: "trash", source: "TrashPage.qml" },
                    { name: "transfers", source: "TransfersPage.qml" },
                    { name: "settings", source: "SettingsPage.qml" }
                ]
                Loader {
                    id: loader
                    required property var modelData
                    readonly property bool current: window.page === modelData.name
                    anchors.fill: parent
                    active: false
                    source: modelData.source
                    opacity: current ? 1 : 0
                    visible: opacity > 0
                    enabled: current
                    focus: current
                    onCurrentChanged: if (current) active = true
                    Component.onCompleted: if (current) active = true
                    Behavior on opacity { NumberAnimation { duration: Kirigami.Units.shortDuration } }
                }
            }
        }
    }

    Toast {
        anchors { horizontalCenter: parent.horizontalCenter; top: parent.top; topMargin: window.gu * 4 }
    }
    Shortcut { sequences: [StandardKey.Quit]; onActivated: window.close() }
}
