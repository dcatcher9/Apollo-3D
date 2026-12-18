"""A test of out-of-scope text: TEST of the pictures whose every text the readers put out of scope (signatures,
copyright lines, watermarks on stills) leave the training mix. -> scope_test.json (their numbers in teach_mix_nl)
and the mix without them. scope_split.py <mix in> <mix out>"""
import json
import os
import random
import sys
from pathlib import Path

TEST = 150
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import paths  # noqa: E402

M = paths.SIMPLE_LABELS


def main():
    B, out = Path(sys.argv[1]) / 's27', Path(sys.argv[2]) / 's27'
    index = json.loads((B / 'index.json').read_text(encoding='utf-8'))
    man = json.loads((B / 'manifest.json').read_text(encoding='utf-8'))
    kind = {i[0]: i[1].rsplit('/', 1)[-1] for i in index}
    whole = sorted(int(k) for f in sorted((M / 'scope_train').glob('part_*.json'))
                   for k, v in json.loads(f.read_text(encoding='utf-8'))['ignore'].items()
                   if v == 'all' and kind[int(k)] == 'text')
    random.Random(27).shuffle(whole)
    test = sorted(whole[:TEST])
    (M / 'scope_test.json').write_text(json.dumps(test))
    out.mkdir(parents=True)
    keep = [n for n in range(man['n']) if n not in set(test)]
    for new, n in enumerate(keep):
        for ext in ('png', 'npz'):
            os.link(B / f'{n:06d}.{ext}', out / f'{new:06d}.{ext}')
    man.update(n=len(keep), shapes=[man['shapes'][n] for n in keep])
    (out / 'manifest.json').write_text(json.dumps(man), encoding='utf-8')
    (out / 'index.json').write_text(json.dumps([[new] + index[n][1:] for new, n in enumerate(keep)], ensure_ascii=False),
                                    encoding='utf-8')
    print('whole-ignore text pictures', len(whole), 'test', len(test), 'mix', len(keep))


if __name__ == '__main__':
    main()
