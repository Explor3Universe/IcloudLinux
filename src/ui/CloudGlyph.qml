// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Shapes
import org.kde.kirigami as Kirigami

// A cloud filled up to a level: with what is stored in it, or, while files are
// on their way, with how much of them has arrived.
Item {
    id: glyph

    property real level: 1
    property color ink: Kirigami.Theme.textColor
    property real emptiness: 0.2 // opacity of the part above the level
    property bool animated: true

    implicitWidth: Kirigami.Units.gridUnit * 4
    implicitHeight: Math.round(width * 0.66)

    Behavior on level {
        enabled: glyph.animated
        NumberAnimation { duration: Kirigami.Units.veryLongDuration * 2; easing.type: Easing.OutCubic }
    }

    component Silhouette: Shape {
        width: 100
        height: 66
        transform: Scale { xScale: glyph.width / 100; yScale: xScale }
        preferredRendererType: Shape.CurveRenderer
        ShapePath {
            fillColor: glyph.ink
            strokeWidth: -1
            PathSvg {
                path: "M27 64C12.6 64 2 53.6 2 40.8 2 29.2 10.4 20 21.6 18.4 26.2 8.4 36 2 47.6 2 61.8 2 73.4 11.4 76.6 24.2 89 24.8 98 33.4 98 44.2 98 55.4 88.8 64 77 64Z"
            }
        }
    }

    Silhouette { opacity: glyph.emptiness }
    Item {
        anchors { left: parent.left; right: parent.right; bottom: parent.bottom }
        height: parent.height * Math.max(0, Math.min(1, glyph.level))
        visible: height >= 0.5
        clip: true
        Silhouette { y: parent.height - glyph.height }
    }
}
