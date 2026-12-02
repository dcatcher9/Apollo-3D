#!/bin/bash
# Download the seven Blender open movies the owner approved on 1 December 2026 (about 915 MB) from Wikimedia
# Commons, one at a time, into their own folder ($TEXT_MASK_BLENDER/download). Their text-free frames are
# hard backgrounds and the 3d pool; their titles and credits are the real-title test. Untrusted input: only
# the approved FFmpeg decodes them later.
#
# Usage: bash fetch_blender.sh <download-dir>
set -u
[ $# -eq 1 ] || { sed -n '2,7p' "$0"; exit 2; }
D=$1
mkdir -p "$D" && cd "$D" || exit 1
C=https://upload.wikimedia.org/wikipedia/commons
for url in \
  $C/transcoded/c/c0/Big_Buck_Bunny_4K.webm/Big_Buck_Bunny_4K.webm.1080p.vp9.webm \
  $C/transcoded/7/7a/Charge_-_Blender_Open_Movie-full_movie.webm/Charge_-_Blender_Open_Movie-full_movie.webm.1080p.vp9.webm \
  $C/3/3f/Coffee_Run_-_Blender_Open_Movie-full_movie.webm \
  $C/transcoded/f/f1/Sintel_movie_4K.webm/Sintel_movie_4K.webm.1080p.vp9.webm \
  $C/a/a5/Spring_-_Blender_Open_Movie.webm \
  $C/7/76/Sprite_Fright_-_Blender_Open_Movie-full_movie.webm \
  $C/3/38/WING_IT%21_-_Blender_Open_Movie-full_movie.webm; do
  name=$(basename "$url")
  if [ -s "$name" ]; then echo "have $name"; continue; fi
  for try in 1 2 3 4; do
    code=$(curl -s -L -A "mask-test-fetch/1.0" -o "$name.part" -w "%{http_code}" "$url")
    if [ "$code" = 200 ]; then mv "$name.part" "$name"; echo "got $name $(stat -c %s "$name")"; break; fi
    echo "HTTP $code for $name, waiting"; rm -f "$name.part"; sleep $((30 * try))
  done
  sleep 10
done
ls -la "$D"
