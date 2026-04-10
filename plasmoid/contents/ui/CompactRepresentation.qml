import QtQuick
import org.kde.kirigami as Kirigami

Item {
    id: root
    required property var backend

    implicitWidth: Kirigami.Units.iconSizes.medium
    implicitHeight: Kirigami.Units.iconSizes.medium

    MouseArea {
        id: compact
        anchors.fill: parent
        hoverEnabled: true
        onClicked: expanded = !expanded
    }

    Kirigami.Icon {
        anchors.fill: parent
        source: "folder-cloud"
        active: compact.containsMouse
        opacity: backend.available ? (backend.connected ? 1.0 : 0.5) : 0.3

        Behavior on opacity { NumberAnimation { duration: 300; easing.type: Easing.OutCubic } }
    }

    // Status dot
    Rectangle {
        id: statusDot
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        width: parent.width * 0.3
        height: width
        radius: width / 2
        visible: backend.available

        color: {
            if (backend.status === "idle") return Kirigami.Theme.positiveTextColor;
            if (backend.status === "syncing" || backend.status === "refreshing") return Kirigami.Theme.highlightColor;
            if (backend.status === "auth_required") return Kirigami.Theme.neutralTextColor;
            if (backend.status === "error") return Kirigami.Theme.negativeTextColor;
            return Kirigami.Theme.disabledTextColor;
        }

        border.width: 1.5
        border.color: Kirigami.Theme.backgroundColor

        Behavior on color { ColorAnimation { duration: 400 } }

        // Pulse when syncing
        SequentialAnimation {
            running: backend.status === "syncing" || backend.status === "refreshing"
            loops: Animation.Infinite
            NumberAnimation { target: statusDot; property: "scale"; to: 1.3; duration: 600; easing.type: Easing.InOutSine }
            NumberAnimation { target: statusDot; property: "scale"; to: 1.0; duration: 600; easing.type: Easing.InOutSine }
            onRunningChanged: if (!running) statusDot.scale = 1.0
        }
    }

    // Pending badge removed per design — the status dot tells the story.
}
