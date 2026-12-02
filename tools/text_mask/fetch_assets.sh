#!/bin/bash
# The overlay assets the owner approved on 1 December 2026: 32 Google Fonts families (ofl/, about 214 MB) for
# overlay_bank.py, the Simple Icons npm package (CC0, about 16 MB unpacked) for logo_bank.py, and PyMuPDF
# into its own new venv (to rasterize the SVG logos). Each download into its own new folder; generic user
# agent; untrusted input.
#
# Usage: [PYTHON=<python>] bash fetch_assets.sh <fonts-dir> <simple-icons-dir> <new-venv-dir>
#        (fonts-dir: $TEXT_MASK_OVERLAY_FONTS; PYTHON: any Python 3.12, for the listings and the venv)
set -u
[ $# -eq 3 ] || { sed -n '2,8p' "$0"; exit 2; }
UA="mask-test-fetch/1.0"
PY=${PYTHON:-python}
F=$1 S=$2 V=$3
mkdir -p "$F"
for f in notosanssc notoserifsc notosanstc notosansjp notoserifjp notosanskr zcoolkuaile zcoolqingkehuangyou mashanzheng \
         zhimangxing longcang liujianmaocao zenmarugothic mplusrounded1c gothica1 bebasneue anton oswald montserrat poppins \
         roboto opensans lato raleway playfairdisplay merriweather lobster pacifico bangers robotocondensed sourcesans3 nunito; do
  mkdir -p "$F/$f"
  curl -s -A "$UA" "https://api.github.com/repos/google/fonts/contents/ofl/$f" | \
    "$PY" -I -c "
import json, sys
for x in json.load(sys.stdin):
    if x['name'].lower().endswith(('.ttf', '.otf')) or x['name'] == 'OFL.txt':
        print(x['name'] + '\t' + x['download_url'])" | tr -d '\r' | while IFS=$'\t' read -r name url; do
    [ -s "$F/$f/$name" ] && continue
    curl -s -L -A "$UA" -o "$F/$f/$name" "$url" || echo "fail $f/$name"
  done
  echo "$f $(ls "$F/$f" | wc -l) files"
done
du -sh "$F"
mkdir -p "$S" && cd "$S" || exit 1
VER=$(curl -s -A "$UA" https://registry.npmjs.org/simple-icons/latest | "$PY" -I -c "import json,sys; print(json.load(sys.stdin)['version'])" | tr -d '\r')
curl -s -L -A "$UA" -o simple-icons-$VER.tgz "https://registry.npmjs.org/simple-icons/-/simple-icons-$VER.tgz"
ls -la "$S"
B=$("$PY" -c "import sys; print(sys.base_prefix)" | tr -d '\r')
[ -e "$V/Scripts/python.exe" ] || "$B/python.exe" -m venv "$V"
"$V/Scripts/python.exe" -m pip install -q pymupdf 2>&1 | grep -v notice
"$V/Scripts/python.exe" -c "import pymupdf; print('pymupdf', pymupdf.__version__)"
echo "assets done"
