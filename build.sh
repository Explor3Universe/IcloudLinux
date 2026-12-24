#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds the RPM packages from the working tree into out/.
#   ./build.sh               on Fedora with the build dependencies installed
#   ./build.sh --container   in a Fedora container, nothing to install
set -euo pipefail
cd "$(dirname "$(readlink -f "$0")")"

version=$(sed -n 's/^Version: *//p' linuxicloud.spec)
mkdir -p out

if [[ ${1:-} == --container ]]; then
    release=$(. /etc/os-release && echo "$VERSION_ID")
    exec podman run --rm --security-opt label=disable -v "$PWD:/src:ro" -v "$PWD/out:/out" \
        "${LINUXICLOUD_IMAGE:-registry.fedoraproject.org/fedora:$release}" bash -c '
            set -e
            cp -r /src /tmp/linuxicloud && cd /tmp/linuxicloud
            rpm -q rpm-build >/dev/null || dnf -y -q install rpm-build "dnf-command(builddep)"
            dnf -y -q builddep linuxicloud.spec
            rm -rf out && ./build.sh && cp out/*.rpm /out/'
fi

top=$(mktemp -d "${TMPDIR:-/var/tmp}/linuxicloud.XXXXXX")
trap 'rm -rf "$top"' EXIT
mkdir "$top/SOURCES"
tar czf "$top/SOURCES/linuxicloud-$version.tar.gz" --transform "s,^\.,linuxicloud-$version," \
    --exclude=./.git --exclude=./out --exclude=./build .
rpmbuild --define "_topdir $top" -ba linuxicloud.spec
find "$top/RPMS" "$top/SRPMS" -name '*.rpm' ! -name '*debug*' -exec cp -v {} out/ \;
