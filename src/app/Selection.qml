// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import io.github.explor3universe.linuxicloud

// Selected entries by id, so that they stay selected when rows move.
QtObject {
    id: selection

    required property var model
    property var chosen: ({}) // id -> true
    property string anchor // where a range starts
    readonly property int count: Object.keys(chosen).length
    // Folders of applications can be opened and downloaded, nothing else.
    readonly property bool editable: count > 0 && !entries().some(entry => entry.library)
    readonly property string summary: {
        const list = entries();
        if (list.length === 1)
            return list[0].name;
        const bytes = list.reduce((sum, entry) => sum + entry.size, 0);
        const files = i18ndp("linuxicloud", "%1 item", "%1 items", list.length);
        return bytes > 0 ? i18ndc("linuxicloud", "number of files, their size", "%1, %2", files, Cloud.formatSize(bytes)) : files;
    }

    function has(id) { return chosen[id] === true; }
    function clear() { chosen = {}; }
    function all() {
        const next = {};
        for (const id of model.ids())
            next[id] = true;
        chosen = next;
    }
    function entries() { return model.chosen(chosen); }
    // What has gone from the view is no longer selected.
    function prune() {
        const left = entries();
        if (left.length === count)
            return;
        const next = {};
        for (const entry of left)
            next[entry.id] = true;
        chosen = next;
    }

    // A click on a row, with the usual meaning of Ctrl and Shift.
    function pick(row, modifiers) {
        const id = model.get(row).id;
        if (modifiers & Qt.ShiftModifier && model.rowOf(anchor) >= 0) {
            const next = modifiers & Qt.ControlModifier ? Object.assign({}, chosen) : {};
            const from = model.rowOf(anchor);
            for (const id of model.ids().slice(Math.min(from, row), Math.max(from, row) + 1))
                next[id] = true;
            chosen = next;
            return;
        }
        anchor = id;
        if (modifiers & Qt.ControlModifier) {
            const next = Object.assign({}, chosen);
            if (next[id])
                delete next[id];
            else
                next[id] = true;
            chosen = next;
        } else {
            chosen = { [id]: true };
        }
    }

    readonly property Connections forgetting: Connections {
        target: selection.model
        // Once for all of them, however many rows go.
        function onRowsRemoved() { if (selection.count > 0) Qt.callLater(selection.prune); }
        function onModelReset() { if (selection.count > 0) Qt.callLater(selection.prune); }
    }
}
