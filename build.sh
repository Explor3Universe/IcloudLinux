#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SPEC="$SCRIPT_DIR/linuxicloud.spec"
SRC_DIR="$SCRIPT_DIR/src"
OUTDIR="$SCRIPT_DIR/out"

TOPDIR="${LINUXICLOUD_BUILD_DIR:-$HOME/.cache/linuxicloud-rpmbuild}"
if [[ "$TOPDIR" == *" "* ]]; then
    echo "ERROR: TOPDIR path contains spaces. Set LINUXICLOUD_BUILD_DIR to a space-free path." >&2
    TOPDIR="/tmp/linuxicloud-rpmbuild"
    echo "Using fallback: $TOPDIR"
fi

SKIP_DEPS=0
for arg in "$@"; do
    case "$arg" in
        --skip-deps) SKIP_DEPS=1 ;;
        -h|--help) echo "Usage: $0 [--skip-deps]"; exit 0 ;;
    esac
done

[[ -f "$SPEC" ]] || { echo "ERROR: $SPEC not found" >&2; exit 1; }
[[ -d "$SRC_DIR" ]] || { echo "ERROR: $SRC_DIR not found" >&2; exit 1; }

NAME=$(awk '/^Name:/    {print $2; exit}' "$SPEC")
VERSION=$(awk '/^Version:/ {print $2; exit}' "$SPEC")
TARBALL="${NAME}-${VERSION}.tar.gz"

echo ">>> Preparing rpmbuild tree at $TOPDIR"
mkdir -p "$TOPDIR"/{BUILD,BUILDROOT,RPMS,SOURCES,SPECS,SRPMS}
mkdir -p "$OUTDIR"

echo ">>> Building source tarball"
TMPDIR_TAR="$(mktemp -d)"
trap 'rm -rf "$TMPDIR_TAR"' EXIT

PKGDIR="$TMPDIR_TAR/${NAME}-${VERSION}"
mkdir -p "$PKGDIR"
cp -r "$SCRIPT_DIR/src" "$PKGDIR/"
cp -r "$SCRIPT_DIR/plasmoid" "$PKGDIR/"
cp -r "$SCRIPT_DIR/data" "$PKGDIR/"
cp -r "$SCRIPT_DIR/python" "$PKGDIR/"
cp "$SCRIPT_DIR/CMakeLists.txt" "$PKGDIR/"
# Optional files
for f in LICENSE README.md; do
    [[ -f "$SCRIPT_DIR/$f" ]] && cp "$SCRIPT_DIR/$f" "$PKGDIR/"
done

tar czf "$TOPDIR/SOURCES/$TARBALL" -C "$TMPDIR_TAR" "${NAME}-${VERSION}"
cp "$SPEC" "$TOPDIR/SPECS/"

if [[ $SKIP_DEPS -eq 0 ]]; then
    echo ">>> Installing build dependencies"
    sudo dnf builddep -y "$SPEC"
else
    echo ">>> Skipping dnf builddep"
fi

echo ">>> Running rpmbuild"
rpmbuild --define "_topdir $TOPDIR" -ba "$TOPDIR/SPECS/$(basename "$SPEC")"

echo ">>> Collecting RPMs"
rm -f "$OUTDIR"/*.rpm
find "$TOPDIR/RPMS" -name '*.rpm' -exec cp -v {} "$OUTDIR/" \;
find "$TOPDIR/SRPMS" -name '*.rpm' -exec cp -v {} "$OUTDIR/" \;

echo ""
echo "Done. RPMs:"
ls -1 "$OUTDIR"/*.rpm 2>/dev/null || echo "(none found)"
echo ""
echo "Install: sudo dnf install $OUTDIR/${NAME}-*.rpm"
