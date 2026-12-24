// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import org.kde.kirigami as Kirigami

// The cloud in the panel. Full when all is well, filling up while files are on
// their way, hollow when there is no connection.
Item {
    id: icon

    readonly property bool busy: Cloud.transfers.active > 0

    CloudGlyph {
        anchors.centerIn: parent
        width: Math.round(Math.min(parent.width, parent.height / 0.66) * 0.92)
        height: width * 0.66
        // In whole pixels: the panel is drawn anew with every change.
        animated: false
        level: Cloud.state !== "online" ? 0 : icon.busy ? Math.round(Cloud.transfers.progress * height) / height : 1
        emptiness: 0.35
    }
    Rectangle {
        anchors { right: parent.right; bottom: parent.bottom }
        width: Math.max(6, Math.round(parent.width * 0.32))
        height: width
        radius: width / 2
        color: Kirigami.Theme.negativeTextColor
        border.width: 1
        border.color: Kirigami.Theme.backgroundColor
        visible: Cloud.available && ((!icon.busy && Cloud.transfers.failed > 0)
                                     || (Cloud.state === "signed-out" && Cloud.problem.length > 0))
    }
}
