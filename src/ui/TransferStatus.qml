// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Layouts
import org.kde.kirigami as Kirigami

// What is moving right now, in one line, however many files it is. Takes no
// room when there is nothing to tell.
Item {
    id: status

    readonly property var transfers: Cloud.transfers
    readonly property bool busy: transfers.active > 0
    readonly property bool stuck: busy && transfers.current.state === "waiting"
    readonly property bool failed: !busy && transfers.failed > 0
    signal clicked()

    implicitHeight: busy || failed ? line.implicitHeight : 0
    opacity: busy || failed ? 1 : 0
    visible: implicitHeight > 0
    clip: true
    Behavior on implicitHeight { NumberAnimation { duration: Kirigami.Units.longDuration; easing.type: Easing.OutCubic } }
    Behavior on opacity { NumberAnimation { duration: Kirigami.Units.longDuration } }

    // What it said last stays readable while it closes.
    property string title
    property string detail
    function describe() {
        const current = transfers.current;
        const problem = transfers.problem;
        if (busy) {
            title = transfers.active === 1 ? current.name
                  : current.upload ? i18ndp("linuxicloud", "Uploading %1 file", "Uploading %1 files", transfers.active)
                                   : i18ndp("linuxicloud", "Downloading %1 file", "Downloading %1 files", transfers.active);
            detail = current.state === "waiting" ? current.explanation : "";
        } else if (failed) {
            title = transfers.failed === 1 ? problem.name
                  : i18ndp("linuxicloud", "%1 file was not transferred", "%1 files were not transferred", transfers.failed);
            detail = problem.explanation;
        }
    }
    Connections {
        target: status.transfers
        function onChanged() { status.describe(); }
    }
    Component.onCompleted: describe()

    RowButton {
        id: line
        width: parent.width
        implicitHeight: Math.round(Kirigami.Units.gridUnit * 3)
        onClicked: status.clicked()
        Accessible.name: status.title

        contentItem: ColumnLayout {
            spacing: Kirigami.Units.smallSpacing
            RowLayout {
                spacing: Kirigami.Units.smallSpacing
                Label {
                    Layout.fillWidth: true
                    text: status.title
                    elide: Text.ElideMiddle
                }
                Label {
                    quiet: true
                    visible: status.busy && !status.stuck
                    text: Math.floor(status.transfers.progress * 100) + " %"
                    font.features: { "tnum": 1 }
                }
                IconButton {
                    implicitWidth: Kirigami.Units.gridUnit * 1.5
                    icon.name: status.failed ? "view-refresh-symbolic" : "window-close-symbolic"
                    text: status.failed ? i18nd("linuxicloud", "Try again") : i18nd("linuxicloud", "Cancel")
                    visible: status.failed || status.transfers.active === 1
                    onClicked: status.failed ? Cloud.retryFailed()
                                             : Cloud.cancelTransfer(status.transfers.current.id)
                }
            }
            Meter {
                Layout.fillWidth: true
                visible: status.busy
                opacity: status.stuck ? 0.4 : 1
                value: status.transfers.progress
            }
            Label {
                Layout.fillWidth: true
                quiet: true
                opacity: 1
                visible: text.length > 0
                text: status.detail
                color: status.failed ? Kirigami.Theme.negativeTextColor : Kirigami.Theme.neutralTextColor
            }
        }
    }
}
