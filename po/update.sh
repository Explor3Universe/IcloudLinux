#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Collects the texts from the sources and merges them into the translations.
set -e
cd "$(dirname "$0")/.."
find src plasmoid \( -name '*.cpp' -o -name '*.h' \) | sort | xgettext --files-from=- --language=C++ --from-code=UTF-8 --kde \
    -ci18n -ki18n:1 -ki18nc:1c,2 -ki18np:1,2 -ki18ncp:1c,2,3 -kki18n:1 -kki18nc:1c,2 \
    --package-name=linuxicloud -o po/linuxicloud.pot
find src plasmoid -name '*.qml' | sort | xgettext --files-from=- --language=JavaScript --from-code=UTF-8 --join-existing \
    -ki18nd:2 -ki18ndc:2c,3 -ki18ndp:2,3 -ki18ndcp:2c,3,4 \
    --package-name=linuxicloud -o po/linuxicloud.pot
for file in po/*/linuxicloud.po; do
    msgmerge --quiet --update --backup=none --no-fuzzy-matching "$file" po/linuxicloud.pot
done
