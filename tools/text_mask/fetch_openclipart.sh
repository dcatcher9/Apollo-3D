#!/bin/bash
# The Openclipart 0.18 drawings as one package, which the owner approved on 1 December 2026: Debian's
# openclipart-png 0.18+dfsg-21 (public domain), downloaded into its own folder and unpacked with ar and tar.
# The PNGs land in <dir>/unpacked/usr/share/openclipart/png, the folder openclipart_keep.py reads and
# MASK_CLIPART_DIR names. Untrusted input: the PNGs are only decoded by PIL later.
#
# Usage: bash fetch_openclipart.sh <dir>        (ar of MSYS2's binutils on the PATH, and tar)
set -u
[ $# -eq 1 ] || { sed -n '2,7p' "$0"; exit 2; }
D=$1
P=openclipart-png_0.18+dfsg-21_all.deb
mkdir -p "$D/download" "$D/unpacked" && cd "$D/download" || exit 1
[ -s $P ] || curl -s -L -A "mask-test-fetch/1.0" -o $P -w "%{http_code} %{size_download}\n" \
  "https://ftp.nl.freebsd.org/debian/pool/main/o/openclipart/$P"
cd "$D/unpacked" && ar x ../download/$P && tar -xf data.tar.xz
find . -name "*.png" | wc -l
