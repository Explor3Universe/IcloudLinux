// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import org.kde.kirigami as Kirigami

Rectangle {
    id: meter

    property real value: 0
    property color ink: Kirigami.Theme.textColor

    implicitHeight: 4
    radius: height / 2
    color: Qt.alpha(Kirigami.Theme.textColor, 0.14)

    Accessible.role: Accessible.ProgressBar

    Rectangle {
        height: parent.height
        radius: parent.radius
        width: Math.max(meter.value > 0 ? height : 0, parent.width * Math.min(1, meter.value))
        color: meter.ink
        Behavior on width { NumberAnimation { duration: 200; easing.type: Easing.OutQuad } }
    }
}
