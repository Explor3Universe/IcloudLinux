// StorageBar — replaces old broken ring with a horizontal capsule bar
// (Apple-style "X of Y" storage indicator). File name is kept as
// StorageRing.qml so existing imports keep working.
import QtQuick
import QtQuick.Layouts
import org.kde.plasma.components as PC3
import org.kde.kirigami as Kirigami

ColumnLayout {
    id: root

    property real usedBytes: 0
    property real totalBytes: 5368709120
    property string usedHuman: ""
    property string totalHuman: ""
    property string freeHuman: ""
    property bool syncing: false
    // Localized labels supplied by parent (FullRepresentation passes backend.tr(...))
    property string labelOf: "of"
    property string labelUsed: "Used"
    property string labelFree: "Free"

    spacing: 10

    readonly property real frac: totalBytes > 0 ? Math.min(usedBytes / totalBytes, 1) : 0
    readonly property int  pct: Math.round(frac * 100)
    readonly property color fillColor:
        frac >= 0.95 ? Kirigami.Theme.negativeTextColor :
        frac >= 0.80 ? Kirigami.Theme.neutralTextColor :
                       Kirigami.Theme.highlightColor

    // Row 1: "4.2 GB of 5 GB" + "84%"
    RowLayout {
        Layout.fillWidth: true
        spacing: 8

        PC3.Label {
            Layout.fillWidth: true
            text: (root.usedHuman.length > 0 ? root.usedHuman : "0")
                  + " " + root.labelOf + " "
                  + (root.totalHuman.length > 0 ? root.totalHuman : "5 GB")
            font.pixelSize: Kirigami.Theme.defaultFont.pixelSize + 2
            font.weight: Font.Bold
            font.letterSpacing: -0.2
            elide: Text.ElideRight
        }

        PC3.Label {
            text: root.pct + "%"
            font.pixelSize: Kirigami.Theme.defaultFont.pixelSize + 2
            font.weight: Font.Bold
            color: root.fillColor
        }
    }

    // Row 2: capsule bar
    Item {
        Layout.fillWidth: true
        implicitHeight: 14

        Rectangle { // track
            anchors.fill: parent
            radius: 7
            color: Qt.rgba(Kirigami.Theme.textColor.r,
                           Kirigami.Theme.textColor.g,
                           Kirigami.Theme.textColor.b, 0.10)
        }

        Rectangle { // fill
            id: fill
            height: parent.height
            width:  parent.width * root.frac
            radius: 7
            color: root.fillColor

            Behavior on width  { NumberAnimation { duration: 650; easing.type: Easing.OutCubic } }
            Behavior on color  { ColorAnimation  { duration: 400 } }

            // UX #7 — don't combine "almost full" red/yellow with a loading
            // pulse; it reads as a warning blink. Only pulse when we're in
            // the normal <80% fill state.
            SequentialAnimation on opacity {
                running: root.syncing && root.frac < 0.80
                loops: Animation.Infinite
                NumberAnimation { to: 0.65; duration: 1100; easing.type: Easing.InOutSine }
                NumberAnimation { to: 1.00; duration: 1100; easing.type: Easing.InOutSine }
            }
        }
    }

    // Row 3: legend
    RowLayout {
        Layout.fillWidth: true
        spacing: 14

        // Used dot (filled)
        RowLayout {
            spacing: 6
            Rectangle {
                width: 8; height: 8; radius: 4
                color: root.fillColor
                Layout.alignment: Qt.AlignVCenter
            }
            PC3.Label {
                text: root.labelUsed + " " + (root.usedHuman.length > 0 ? root.usedHuman : "0")
                font.pixelSize: Kirigami.Theme.smallFont.pixelSize
                opacity: 0.65
                font.weight: Font.Medium
            }
        }

        // Free dot (outlined)
        RowLayout {
            spacing: 6
            Rectangle {
                width: 8; height: 8; radius: 4
                color: "transparent"
                border.width: 1.5
                border.color: Qt.rgba(Kirigami.Theme.textColor.r,
                                       Kirigami.Theme.textColor.g,
                                       Kirigami.Theme.textColor.b, 0.55)
                Layout.alignment: Qt.AlignVCenter
            }
            PC3.Label {
                text: root.labelFree + " " + (root.freeHuman.length > 0 ? root.freeHuman : "—")
                font.pixelSize: Kirigami.Theme.smallFont.pixelSize
                opacity: 0.65
                font.weight: Font.Medium
            }
        }

        Item { Layout.fillWidth: true }
    }
}
