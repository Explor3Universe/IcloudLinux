// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import org.kde.kirigami as Kirigami

Text {
    property bool quiet: false

    color: Kirigami.Theme.textColor
    opacity: quiet ? 0.65 : 1
    font: quiet ? Kirigami.Theme.smallFont : Kirigami.Theme.defaultFont
    textFormat: Text.PlainText
    elide: Text.ElideRight
    verticalAlignment: Text.AlignVCenter
    linkColor: Kirigami.Theme.linkColor
}
