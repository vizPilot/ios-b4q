#!/bin/sh
# Wrap the shim boot image in an Odin AP tar for the Galaxy Z Flip 4 (b4q).
#
#   tools/mkodin-tar.sh [shim/out/shim-boot.img] [shim/out/b4q-boot.tar]
#
# Odin expects the AP file to be a tar whose entry is named boot.img. Both the
# plain .tar and a .tar.md5 checksum file are written. This does NOT flash
# anything; it only packages the image.
set -eu
here=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
img=${1:-$here/shim/out/shim-boot.img}
out=${2:-$here/shim/out/b4q-boot.tar}
[ -f "$img" ] || { echo "error: $img missing; build the shim first" >&2; exit 1; }

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT INT TERM
cp "$img" "$tmp/boot.img"
tar -C "$tmp" -cf "$out" boot.img
if command -v md5sum >/dev/null 2>&1; then
	md5sum "$out" > "$out.md5"
fi
ls -l "$out"
[ -f "$out.md5" ] && cat "$out.md5"
