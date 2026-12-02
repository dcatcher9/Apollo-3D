#!/bin/bash
# The bulk CC0 downloads the owner approved on 1 December 2026, each into its own folder: deepghs/anime-bg
# (all 5 tar shards and their indexes, 8.71 GB) and multimodalart/steamboat-willy-frames (480 frames,
# 0.63 GB), both from Hugging Face. mine.py reads them where they are (the anime-bg tars by their indexes);
# untrusted input, decoded only by PIL later. One file at a time, generic user agent, resumable.
#
# Usage: [PYTHON=<python>] bash fetch_bulk.sh <anime-bg-dir> <steamboat-dir>
set -u
[ $# -eq 2 ] || { sed -n '2,8p' "$0"; exit 2; }
PY=${PYTHON:-python}
UA="mask-test-fetch/1.0"
get() {  # url file
  [ -s "$2" ] && { echo "have $2"; return; }
  for try in 1 2 3 4 5; do
    code=$(curl -s -L -A "$UA" -C - -o "$2.part" -w "%{http_code}" "$1")
    if [ "$code" = 200 ] || [ "$code" = 206 ]; then mv "$2.part" "$2"; echo "got $2 $(stat -c %s "$2")"; return; fi
    echo "HTTP $code for $2, waiting"; sleep $((20 * try))
  done
}
A=$1 S=$2
mkdir -p "$A" && cd "$A" || exit 1
get "https://huggingface.co/datasets/deepghs/anime-bg/resolve/main/README.md" README.md
get "https://huggingface.co/datasets/deepghs/anime-bg/resolve/main/images.csv" images.csv
for k in 00 01 02 03 04; do
  get "https://huggingface.co/datasets/deepghs/anime-bg/resolve/main/images/bg-$k.json" bg-$k.json
  get "https://huggingface.co/datasets/deepghs/anime-bg/resolve/main/images/bg-$k.tar" bg-$k.tar
done
mkdir -p "$S" && cd "$S" || exit 1
curl -s -A "$UA" "https://huggingface.co/api/datasets/multimodalart/steamboat-willy-frames" | \
  "$PY" -I -c "import json,sys; print('\n'.join(s['rfilename'] for s in json.load(sys.stdin)['siblings'] if s['rfilename'].endswith('.png') and ' ' not in s['rfilename']))" | tr -d '\r' > files.txt
# (the 10 names with a space are "frame_NNNN_resized 2.png" copies of frames already listed; skipped)
while read -r f; do
  get "https://huggingface.co/datasets/multimodalart/steamboat-willy-frames/resolve/main/$f" "$f"
done < files.txt
echo "all downloads done"
du -sh "$A" "$S"
