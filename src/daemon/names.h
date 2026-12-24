// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QString>

namespace icloud {

// iCloud and a Unix filesystem disagree on names. Apple allows a slash, which
// macOS shows as a colon, and stores accented letters as it received them,
// often decomposed. Here a name is always composed (NFC), so that "й" typed on
// this keyboard finds the "й" written on a Mac.
QString nameFromCloud(const QString &name);
QString nameToCloud(const QString &name);

// "photo.jpg", 2 -> "photo 2.jpg", the way Apple numbers copies.
QString numberedName(const QString &name, int number);

// "report.pdf", "recovered" -> "report (recovered).pdf"
QString markedName(const QString &name, const QString &mark);

// Files programs keep only while they work: locks, swap files, downloads in
// progress. They never leave this computer. Most are renamed when finished,
// and then they do.
bool isScratchName(const QString &name);

} // namespace icloud
