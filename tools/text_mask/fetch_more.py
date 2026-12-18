"""The six more open movies the owner approved on 1 December 2026 ("都批准"), from Wikimedia Commons (CC BY),
for real titles and credits to train on (real_title_test2.py's training set): Elephants Dream (1080p
transcode), Tears of Steel 1080p, Cosmos Laundromat, HERO, The Daily Dweebs and Glass Half (about 1.76 GB).
Generic user agent, resumable, untrusted input (only decoded later by the approved FFmpeg).

Usage: python -I fetch_more.py <out-dir>
"""
import json
import sys
import time
import urllib.parse
import urllib.request
from pathlib import Path

UA = {'User-Agent': 'mask-test-fetch/1.0'}


def get(url, dst, tries=4):
    if dst.exists() and dst.stat().st_size > 0:
        return 'have'
    for t in range(tries):
        try:
            with urllib.request.urlopen(urllib.request.Request(url, headers=UA), timeout=300) as r:
                data = r.read()
            tmp = dst.with_name(dst.name + '.part')
            tmp.write_bytes(data)
            tmp.replace(dst)
            return 'got'
        except Exception as e:  # noqa: BLE001 (retried, then reported)
            if getattr(e, 'code', None) == 404:
                return 'missing'
            time.sleep(15 * (t + 1))
    return 'fail'


def main():
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    d = Path(sys.argv[1])
    d.mkdir(parents=True, exist_ok=True)
    titles = ['Tears_of_Steel_1080p.webm', 'Cosmos_Laundromat_-_First_Cycle_-_Official_Blender_Foundation_release.webm',
              'HERO_-_Blender_Open_Movie-full_movie.webm', 'The_Daily_Dweebs_-_Blender_Open_Movie-full_movie.webm',
              'Glass_Half_-_Blender_Open_Movie-full_movie.webm']
    q = urllib.parse.urlencode({'action': 'query', 'format': 'json', 'prop': 'imageinfo', 'iiprop': 'url|size',
                                'titles': '|'.join('File:' + t for t in titles)})
    with urllib.request.urlopen(urllib.request.Request('https://commons.wikimedia.org/w/api.php?' + q, headers=UA)) as r:
        pages = json.load(r)['query']['pages'].values()
    urls = [(p['imageinfo'][0]['url'], p['title'][5:].replace(' ', '_')) for p in pages if 'imageinfo' in p]
    urls.append(('https://upload.wikimedia.org/wikipedia/commons/transcoded/2/28/Elephants_Dream_%282006%29_1080p24.webm/'
                 'Elephants_Dream_%282006%29_1080p24.webm.1080p.vp9.webm', 'Elephants_Dream_1080p.webm'))
    for url, name in urls:
        print(get(url, d / name), name, flush=True)
        time.sleep(5)


if __name__ == '__main__':
    main()
