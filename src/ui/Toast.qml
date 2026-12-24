// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import org.kde.kirigami as Kirigami

// Says what went wrong with something the user has just asked for.
Rectangle {
    id: toast

    function show(message) {
        label.text = message;
        opacity = 1;
        timer.restart();
    }

    width: Math.min(label.implicitWidth + Kirigami.Units.gridUnit * 2, parent.width * 0.8)
    height: label.implicitHeight + Kirigami.Units.largeSpacing * 2
    radius: Kirigami.Units.cornerRadius * 2
    color: Kirigami.Theme.textColor
    opacity: 0
    visible: opacity > 0
    Behavior on opacity { NumberAnimation { duration: Kirigami.Units.longDuration } }

    Accessible.role: Accessible.AlertMessage
    Accessible.name: label.text

    Label {
        id: label
        anchors.fill: parent
        anchors.margins: Kirigami.Units.largeSpacing
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.Wrap
        color: Kirigami.Theme.backgroundColor
    }
    Connections {
        target: Cloud
        function onFailed(message) { toast.show(message); }
    }
    Timer { id: timer; interval: 5000; onTriggered: toast.opacity = 0 }
    TapHandler { onTapped: toast.opacity = 0 }
}
