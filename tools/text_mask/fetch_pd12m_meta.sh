#!/bin/bash
# PD12M's metadata the owner approved on 1 December 2026: the 125 parquet files (2.34 GB: captions, sizes,
# image URLs; no images) from Hugging Face's Spawning/PD12M, into their own folder, one at a time. Then
# pd12m_pick.py chooses pictures by caption and fetch_pd12m_images.py downloads them.
#
# Usage: bash fetch_pd12m_meta.sh <metadata-dir>        ($TEXT_MASK_PD12M/metadata)
set -u
[ $# -eq 1 ] || { sed -n '2,6p' "$0"; exit 2; }
D=$1
mkdir -p "$D" && cd "$D" || exit 1
UA="mask-test-fetch/1.0"
for k in $(seq -f "%03g" 0 124); do
  f=pd12m.$k.parquet
  [ -s $f ] && continue
  for try in 1 2 3 4 5; do
    code=$(curl -s -L -A "$UA" -o $f.part -w "%{http_code}" "https://huggingface.co/datasets/Spawning/PD12M/resolve/main/metadata/$f")
    if [ "$code" = 200 ]; then mv $f.part $f; break; fi
    echo "HTTP $code for $f, waiting"; rm -f $f.part; sleep $((20 * try))
  done
done
ls "$D"/*.parquet | wc -l
du -sh "$D"
