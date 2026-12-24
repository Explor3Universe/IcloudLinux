// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Layouts
import QtQuick.Templates as T
import org.kde.kirigami as Kirigami
import io.github.explor3universe.linuxicloud

// Files as icons or as a list. Both run on the same GridView: a list is a grid
// with one column, and switching keeps the place and the selection.
FocusScope {
    id: view

    required property var model
    required property var selection
    property bool grid: true
    property int sortBy: FolderModel.ByName
    property real bottomSpace: 0

    signal opened(var entry)
    signal menuRequested()
    signal placeMenuRequested()
    signal sortRequested(int order)

    readonly property int gu: Kirigami.Units.gridUnit

    // The old folder makes way at once; the new one slides in when it is here.
    property int direction: 1
    function leave(towards) {
        direction = towards < 0 ? -1 : 1;
        entrance.stop();
        flow.opacity = 0;
        if (model.ready)
            entrance.start();
    }
    Connections {
        target: view.model
        function onReadyChanged() {
            if (view.model.ready)
                entrance.restart();
        }
    }
    ParallelAnimation {
        id: entrance
        NumberAnimation { target: flow; property: "opacity"; from: 0; to: 1; duration: 160; easing.type: Easing.OutQuad }
        NumberAnimation { target: slide; property: "x"; from: view.direction * view.gu * 1.2; to: 0; duration: 220; easing.type: Easing.OutCubic }
    }

    RowLayout {
        id: header
        width: parent.width
        height: view.grid ? 0 : view.gu * 1.8
        visible: !view.grid && view.model.count > 0
        spacing: 0

        component Column: T.AbstractButton {
            id: column
            property int order
            readonly property bool current: view.sortBy === order
            property int alignment: Text.AlignLeft
            hoverEnabled: true
            focusPolicy: Qt.TabFocus
            implicitHeight: header.height
            onClicked: view.sortRequested(order)
            contentItem: Label {
                quiet: true
                text: column.text
                opacity: column.current || column.hovered ? 1 : 0.6
                font.weight: column.current ? Font.DemiBold : Font.Normal
                horizontalAlignment: column.alignment
            }
        }
        Column {
            Layout.fillWidth: true
            Layout.leftMargin: Kirigami.Units.largeSpacing * 2 + Kirigami.Units.iconSizes.smallMedium
            order: FolderModel.ByName
            text: i18nd("linuxicloud", "Name")
        }
        Column {
            Layout.preferredWidth: view.gu * 5
            order: FolderModel.BySize
            alignment: Text.AlignRight
            text: i18nd("linuxicloud", "Size")
        }
        Column {
            Layout.preferredWidth: view.gu * 8
            Layout.rightMargin: Kirigami.Units.largeSpacing
            order: FolderModel.ByDate
            alignment: Text.AlignRight
            text: i18nd("linuxicloud", "Changed")
        }
    }

    GridView {
        id: flow
        anchors { fill: parent; topMargin: header.height }
        transform: Translate { id: slide }
        focus: true
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        bottomMargin: view.bottomSpace
        cacheBuffer: height
        model: view.model
        keyNavigationEnabled: true
        currentIndex: -1

        readonly property int columns: view.grid ? Math.max(1, Math.floor(width / (view.gu * 6.6))) : 1
        cellWidth: Math.floor(width / columns)
        cellHeight: Math.round(view.gu * (view.grid ? 6.5 : 2.1))

        onCurrentIndexChanged: {
            if (currentIndex >= 0 && activeFocus && keyboard) {
                view.selection.pick(currentIndex, modifiers);
                keyboard = false;
            }
        }
        // Moving with the keys selects, like in any file manager.
        property bool keyboard: false
        property int modifiers: 0
        Keys.onPressed: event => {
            // With Alt the arrows belong to the page: back, forward, up.
            keyNavigationEnabled = !(event.modifiers & Qt.AltModifier);
            const page = columns * Math.max(1, Math.floor(height / cellHeight));
            const jumps = { [Qt.Key_Home]: -count, [Qt.Key_End]: count, [Qt.Key_PageUp]: -page, [Qt.Key_PageDown]: page };
            if (event.key in jumps && count > 0) {
                keyboard = true;
                modifiers = event.modifiers;
                currentIndex = Math.max(0, Math.min(count - 1, Math.max(0, currentIndex) + jumps[event.key]));
                positionViewAtIndex(currentIndex, GridView.Contain);
                event.accepted = true;
                return;
            }
            keyboard = [Qt.Key_Left, Qt.Key_Right, Qt.Key_Up, Qt.Key_Down].includes(event.key) && !(event.modifiers & Qt.AltModifier);
            modifiers = event.modifiers;
            if (keyboard && currentIndex < 0 && count > 0) {
                currentIndex = 0;
                event.accepted = true;
            } else if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter) && view.selection.count === 1) {
                view.opened(view.selection.entries()[0]);
                event.accepted = true;
            } else {
                event.accepted = false;
            }
        }

        T.ScrollBar.vertical: ThinScrollBar { }

        add: Transition { NumberAnimation { property: "opacity"; from: 0; to: 1; duration: 200 } }
        remove: Transition { NumberAnimation { property: "opacity"; to: 0; duration: 140 } }
        displaced: Transition {
            NumberAnimation { properties: "x,y"; duration: 220; easing.type: Easing.OutCubic }
            NumberAnimation { property: "opacity"; to: 1; duration: 0 }
        }
        move: displaced

        TapHandler { // beside the files
            onTapped: { view.selection.clear(); flow.forceActiveFocus(); }
        }
        TapHandler {
            acceptedButtons: Qt.RightButton
            onTapped: { view.selection.clear(); view.placeMenuRequested(); }
        }

        delegate: EntryItem {
            width: flow.cellWidth
            height: flow.cellHeight
            tile: view.grid
            chosen: view.selection.has(itemId)
            onPicked: modifiers => {
                flow.keyboard = false;
                flow.currentIndex = index;
                flow.forceActiveFocus();
                view.selection.pick(index, modifiers);
            }
            onOpened: view.opened(view.model.get(index))
            onMenuRequested: {
                if (!chosen)
                    view.selection.pick(index, 0);
                view.menuRequested();
            }
            dragged: () => view.selection.has(itemId) ? view.selection.entries() : [view.model.get(index)]
        }
    }
}
