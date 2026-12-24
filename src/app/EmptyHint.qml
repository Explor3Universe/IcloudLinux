// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import org.kde.kirigami as Kirigami
import io.github.explor3universe.linuxicloud

// Stands in for a list that has nothing to show, or nothing yet.
Item {
    id: hint

    property var model
    property string text

    Column {
        anchors.centerIn: parent
        spacing: Kirigami.Units.gridUnit
        visible: hint.model.count === 0 && !glyph.waiting && (hint.model.error.length > 0 || hint.model.ready)
        Label {
            width: Math.min(hint.width - Kirigami.Units.gridUnit * 4, Kirigami.Units.gridUnit * 24)
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            quiet: true
            font: Kirigami.Theme.defaultFont
            text: hint.model.error || hint.text
        }
        PushButton {
            anchors.horizontalCenter: parent.horizontalCenter
            visible: hint.model.error.length > 0
            text: i18nd("linuxicloud", "Try again")
            onClicked: hint.model.refresh()
        }
    }
    CloudGlyph {
        id: glyph
        anchors.centerIn: parent
        width: Kirigami.Units.gridUnit * 4
        height: width * 0.66
        level: 0.5
        opacity: 0
        // A quick answer needs no sign of waiting.
        readonly property bool waiting: hint.model.loading && !hint.model.ready
        SequentialAnimation on opacity {
            running: glyph.waiting
            PauseAnimation { duration: 400 }
            SequentialAnimation {
                loops: Animation.Infinite
                NumberAnimation { to: 0.7; duration: 700; easing.type: Easing.InOutSine }
                NumberAnimation { to: 0.25; duration: 700; easing.type: Easing.InOutSine }
            }
            onStopped: glyph.opacity = 0
        }
    }
}
