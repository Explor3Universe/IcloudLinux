// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Layouts
import org.kde.kirigami as Kirigami

// Everything there is to see before there are files: starting, signing in,
// waiting for Apple.
Item {
    id: pane

    property bool shown: true
    readonly property string cloudState: Cloud.state
    readonly property bool busy: cloudState === "starting" || cloudState === "connecting" || cloudState === "signing-in"

    ColumnLayout {
        anchors.centerIn: parent
        width: Math.min(parent.width - Kirigami.Units.gridUnit * 2, Kirigami.Units.gridUnit * 20)
        spacing: Kirigami.Units.largeSpacing

        CloudGlyph {
            id: glyph
            Layout.alignment: Qt.AlignHCenter
            Layout.preferredWidth: Kirigami.Units.gridUnit * 7
            Layout.preferredHeight: width * 0.66
            Layout.bottomMargin: Kirigami.Units.largeSpacing
            level: pane.busy ? 0.5 : 0
            emptiness: 0.16

            SequentialAnimation on opacity {
                running: pane.busy && pane.visible && pane.shown
                loops: Animation.Infinite
                NumberAnimation { to: 0.5; duration: 900; easing.type: Easing.InOutSine }
                NumberAnimation { to: 1; duration: 900; easing.type: Easing.InOutSine }
                onStopped: glyph.opacity = 1
            }
        }
        Label {
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            font.pixelSize: Math.round(Kirigami.Theme.defaultFont.pixelSize * 1.35)
            font.weight: Font.DemiBold
            text: {
                switch (pane.cloudState) {
                case "unavailable": return i18nd("linuxicloud", "The iCloud service is not running");
                case "signing-in": return i18nd("linuxicloud", "Sign in in the window that has opened");
                case "approval": return i18nd("linuxicloud", "Confirm on your iPhone");
                case "signed-out": return i18nd("linuxicloud", "Your iCloud Drive, right here");
                default: return i18nd("linuxicloud", "Connecting to iCloud");
                }
            }
        }
        Label {
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            quiet: true
            font: Kirigami.Theme.defaultFont
            visible: text.length > 0
            text: {
                switch (pane.cloudState) {
                case "signing-in": return i18nd("linuxicloud", "It shows Apple's own page. Your password goes to Apple only.");
                case "approval": return i18nd("linuxicloud", "Advanced Data Protection is on, so a trusted device has to allow access.");
                case "signed-out": return i18nd("linuxicloud", "Files open straight from iCloud. Nothing is copied to this computer in advance.");
                default: return "";
                }
            }
        }
        Label {
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            color: Kirigami.Theme.negativeTextColor
            visible: text.length > 0 && pane.cloudState === "signed-out"
            text: Cloud.problem
        }
        PushButton {
            Layout.alignment: Qt.AlignHCenter
            Layout.topMargin: Kirigami.Units.largeSpacing
            visible: ["signed-out", "unavailable", "signing-in", "approval"].includes(pane.cloudState)
            primary: pane.cloudState === "signed-out" || pane.cloudState === "unavailable"
            text: pane.cloudState === "signing-in" ? i18nd("linuxicloud", "Cancel")
                : pane.cloudState === "approval" ? i18nd("linuxicloud", "Sign out")
                : pane.cloudState === "unavailable" ? i18nd("linuxicloud", "Start")
                                                    : i18nd("linuxicloud", "Sign in")
            onClicked: pane.cloudState === "signing-in" ? Cloud.cancelSignIn()
                     : pane.cloudState === "approval" ? Cloud.signOut()
                     : pane.cloudState === "unavailable" ? Cloud.start() : Cloud.signIn()
        }
    }
}
