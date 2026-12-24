// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import org.kde.kirigami as Kirigami
import io.github.explor3universe.linuxicloud

// One file or folder, as a tile or as a line.
Item {
    id: item

    required property int index
    required property string itemId
    required property string name
    required property string path
    required property string fileIcon
    required property bool folder
    required property bool library
    required property real size
    required property real modified
    required property int children
    required property bool pending

    property bool tile: true
    property bool chosen: false
    property var dragged // function() -> entries that come along

    signal picked(int modifiers)
    signal opened()
    signal menuRequested()

    Accessible.role: Accessible.ListItem
    Accessible.name: name
    Accessible.selected: chosen
    Accessible.onPressAction: opened()

    readonly property string sizeText: folder ? (children >= 0 ? i18ndp("linuxicloud", "%1 item", "%1 items", children) : "")
                                              : Cloud.formatSize(size)

    Rectangle {
        anchors.fill: parent
        anchors.margins: item.tile ? 2 : 0
        radius: Kirigami.Units.cornerRadius * 1.6
        color: Qt.alpha(Kirigami.Theme.textColor, drop.containsDrag ? 0.22 : item.chosen ? 0.14 : hover.hovered ? 0.07 : 0)
        Behavior on color { ColorAnimation { duration: Kirigami.Units.shortDuration } }
    }

    Kirigami.Icon {
        id: icon
        readonly property int side: item.tile ? Math.round(Kirigami.Units.gridUnit * 3.2) : Kirigami.Units.iconSizes.smallMedium
        width: side
        height: side
        x: item.tile ? Math.round((item.width - side) / 2) : Kirigami.Units.largeSpacing
        y: item.tile ? Kirigami.Units.largeSpacing : Math.round((item.height - side) / 2)
        source: item.fileIcon
        animated: false
        opacity: item.pending ? 0.5 : 1
        Behavior on opacity { NumberAnimation { duration: Kirigami.Units.longDuration } }
    }

    Label {
        id: label
        x: item.tile ? 6 : icon.x + icon.width + Kirigami.Units.largeSpacing
        y: item.tile ? icon.y + icon.height + Kirigami.Units.smallSpacing : 0
        width: (item.tile ? item.width - 6 : sizeLabel.x) - x
        height: item.height - y - (item.tile ? 2 : 0)
        text: item.name
        font: item.tile ? Kirigami.Theme.smallFont : Kirigami.Theme.defaultFont
        horizontalAlignment: item.tile ? Text.AlignHCenter : Text.AlignLeft
        verticalAlignment: item.tile ? Text.AlignTop : Text.AlignVCenter
        wrapMode: item.tile ? Text.WrapAtWordBoundaryOrAnywhere : Text.NoWrap
        maximumLineCount: item.tile ? 2 : 1
        elide: item.tile ? Text.ElideRight : Text.ElideMiddle
    }
    Label {
        id: sizeLabel
        visible: !item.tile
        anchors { right: dateLabel.left; verticalCenter: parent.verticalCenter }
        width: Kirigami.Units.gridUnit * 5
        horizontalAlignment: Text.AlignRight
        quiet: true
        text: visible ? item.sizeText : ""
    }
    Label {
        id: dateLabel
        visible: !item.tile
        anchors { right: parent.right; rightMargin: Kirigami.Units.largeSpacing; verticalCenter: parent.verticalCenter }
        width: Kirigami.Units.gridUnit * 8
        horizontalAlignment: Text.AlignRight
        quiet: true
        text: !visible ? "" : item.pending ? i18nd("linuxicloud", "uploading") : Cloud.formatAge(item.modified, Cloud.minute)
    }

    HoverHandler { id: hover }
    TapHandler {
        id: tap
        acceptedButtons: Qt.LeftButton
        gesturePolicy: TapHandler.ReleaseWithinBounds
        onSingleTapped: {
            const modifiers = tap.point.modifiers;
            item.picked(modifiers);
            if (Application.styleHints.singleClickActivation && modifiers === Qt.NoModifier)
                item.opened();
        }
        onDoubleTapped: if (!Application.styleHints.singleClickActivation) item.opened()
    }
    TapHandler {
        acceptedButtons: Qt.RightButton
        onTapped: item.menuRequested()
    }

    // Out to other programs as files, onto a folder here as a move.
    Item {
        id: cargo
        property var ids: []
        Drag.dragType: Drag.Automatic
        Drag.supportedActions: Qt.CopyAction | Qt.MoveAction
        Drag.proposedAction: Qt.CopyAction
    }
    DragHandler {
        id: dragger
        target: null
        onActiveChanged: {
            if (!active) {
                cargo.Drag.active = false;
                return;
            }
            const entries = item.dragged();
            cargo.ids = entries.filter(entry => !entry.library).map(entry => entry.id);
            cargo.Drag.mimeData = Cloud.mounted
                ? { "text/uri-list": entries.map(entry => Cloud.url(entry.path)).join("\r\n") } : {};
            icon.grabToImage(result => {
                cargo.Drag.imageSource = result.url;
                cargo.Drag.active = dragger.active; // with the picture, not before it
            });
        }
    }
    DropArea {
        id: drop
        anchors.fill: parent
        enabled: item.folder
        onEntered: drag => {
            // Not onto itself.
            if (drag.source ? (drag.source.ids ?? []).includes(item.itemId) : !drag.hasUrls || !Cloud.canUpload(drag.urls))
                drag.accepted = false;
        }
        onDropped: event => {
            if (event.source?.ids)
                Cloud.move(event.source.ids, item.itemId);
            else
                Cloud.upload(event.urls, item.itemId);
            event.accept(event.source ? Qt.MoveAction : Qt.CopyAction);
        }
    }
}
