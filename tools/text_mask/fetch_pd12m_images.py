"""PD12M pictures the owner approved on 1 December 2026: the first PER of each style in pick.json (500 a
style, about 4,300 pictures, about 18 GB of originals), each shrunk on arrival to a long side of at most
1920 and saved as JPEG; the original is never written to disk. Untrusted input: decoded only by PIL, run
with python -I. Generic user agent, 4 at a time, resumable (existing outputs are skipped).

Usage: python -I fetch_pd12m_images.py <pick.json> <out-dir> [PER]     (out-dir: $TEXT_MASK_PD12M/images)
"""
import io
import json
import sys
import time
import urllib.request
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from PIL import Image

if len(sys.argv) < 3:
    raise SystemExit(__doc__)
Image.MAX_IMAGE_PIXELS = 250_000_000
pick, out = json.loads(Path(sys.argv[1]).read_text()), Path(sys.argv[2])
PER = int(sys.argv[3]) if len(sys.argv) > 3 else 500
todo, count = [], {}
for p in pick:
    if count.get(p['style'], 0) < PER:
        count[p['style']] = count.get(p['style'], 0) + 1
        todo.append(p)
for s in count:
    (out / s).mkdir(parents=True, exist_ok=True)


def get(p):
    dst = out / p['style'] / f"{p['id']}.jpg"
    if dst.exists():
        return 'have', 0
    for t in range(4):
        try:
            req = urllib.request.Request(p['url'], headers={'User-Agent': 'mask-test-fetch/1.0'})
            with urllib.request.urlopen(req, timeout=120) as r:
                data = r.read()
            im = Image.open(io.BytesIO(data))
            im.draft('RGB', (1920, 1920))
            im = im.convert('RGB')
            if max(im.size) > 1920:
                s = 1920 / max(im.size)
                im = im.resize((round(im.width * s), round(im.height * s)), Image.LANCZOS)
            tmp = dst.with_suffix('.part')
            im.save(tmp, 'JPEG', quality=92)
            tmp.replace(dst)
            return 'got', len(data)
        except Exception as e:  # noqa: BLE001 (a failed picture is retried, then skipped)
            err = e
            time.sleep(10 * (t + 1))
    return f'fail {err}', 0


done = got = 0
nbytes = 0
with ThreadPoolExecutor(4) as ex:
    for st, b in ex.map(get, todo):
        done += 1
        nbytes += b
        got += st == 'got'
        if st.startswith('fail'):
            print(st, flush=True)
        if done % 200 == 0:
            print(f'{done}/{len(todo)}  downloaded {nbytes / 1e9:.1f} GB', flush=True)
print(f'done {done}/{len(todo)}, {got} new, {nbytes / 1e9:.1f} GB downloaded')
