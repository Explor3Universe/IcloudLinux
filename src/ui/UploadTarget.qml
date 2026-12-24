// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

// Takes files of this computer.
DropArea {
    id: target

    property string folder // id, empty for the top of the drive
    property string folderName: i18nd("linuxicloud", "iCloud Drive")

    keys: ["text/uri-list"]
    onEntered: drag => {
        if (drag.source || !drag.hasUrls || !Cloud.canUpload(drag.urls))
            drag.accepted = false;
    }
    onDropped: drop => {
        Cloud.upload(drop.urls, target.folder);
        drop.accept(Qt.CopyAction);
    }
}
