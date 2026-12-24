// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Layouts
import org.kde.kirigami as Kirigami
import io.github.explor3universe.linuxicloud

RowLayout {
    id: header

    property string title

    height: Kirigami.Units.gridUnit * 3
    spacing: Kirigami.Units.smallSpacing

    Label {
        Layout.fillWidth: true
        text: header.title
        font.pixelSize: Math.round(Kirigami.Theme.defaultFont.pixelSize * 1.35)
        font.weight: Font.DemiBold
    }
}
