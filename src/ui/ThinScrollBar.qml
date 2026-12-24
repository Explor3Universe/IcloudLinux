// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Templates as T
import org.kde.kirigami as Kirigami

// Lies on top of the content and shows up while it is needed.
T.ScrollBar {
    id: bar

    implicitWidth: 10
    padding: 3
    minimumSize: 0.08
    visible: size < 1

    contentItem: Rectangle {
        implicitWidth: 4
        radius: 2
        color: Qt.alpha(Kirigami.Theme.textColor, bar.pressed ? 0.6 : bar.hovered ? 0.45 : 0.28)
        opacity: bar.active ? 1 : 0
        Behavior on opacity { NumberAnimation { duration: Kirigami.Units.longDuration } }
    }
}
