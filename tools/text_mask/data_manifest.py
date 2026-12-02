"""The data the candidate whole-picture model was trained and scored on, file by file (owner 1 December 2026:
the lists and hashes go into git, the pictures stay outside): every file the balanced sampler, the banks and
the tests read, with its size and SHA-256, named by the outside-data variable it lies under. Writes
data/manifest.jsonl (one file a line: group, variable, path under it, bytes, sha256) and prints the size of
each group. `--check` reads the manifest and reports files that are missing or differ.

Run with the candidate's environment (README, whole-picture model: MASK_QUOTA, MASK_OVERLAY_BANK,
MASK_LOGO_BANK, MASK_REAL_TITLES, MASK_CLIPART_DIR, and the TEXT_MASK_* variables), FP_NEW=1 FP_DOODLES=1.
Usage: python -I data_manifest.py [--check]
"""
import hashlib
import json
import os
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

OUT = Path(__file__).parent / 'data' / 'manifest.jsonl'
ROOTS = {  # the variables, longest path first so that a nested root wins
    'TEXT_MASK_STUDY': os.environ.get('TEXT_MASK_STUDY'), 'TEXT_MASK_WORK': os.environ.get('TEXT_MASK_WORK'),
    'TEXT_MASK_BLENDER': os.environ.get('TEXT_MASK_BLENDER'), 'TEXT_MASK_MINED': os.environ.get('TEXT_MASK_MINED'),
    'TEXT_MASK_SORTED': os.environ.get('TEXT_MASK_SORTED'), 'TEXT_MASK_PD12M': os.environ.get('TEXT_MASK_PD12M'),
    'TEXT_MASK_REAL_TITLES': os.environ.get('TEXT_MASK_REAL_TITLES'), 'TEXT_MASK_FP_TEST': os.environ.get('TEXT_MASK_FP_TEST'),
    'TEXT_MASK_DRAWINGS_TEST': os.environ.get('TEXT_MASK_DRAWINGS_TEST'), 'MASK_CLIPART_DIR': os.environ.get('MASK_CLIPART_DIR'),
    'MASK_OVERLAY_BANK': os.environ.get('MASK_OVERLAY_BANK'), 'MASK_LOGO_BANK': os.environ.get('MASK_LOGO_BANK'),
    'MASK_REAL_TITLES': os.environ.get('MASK_REAL_TITLES'), 'TEXT_MASK_OVERLAY_TEST': os.environ.get('TEXT_MASK_OVERLAY_TEST'),
}
ROOTS = sorted(((k, Path(v).resolve()) for k, v in ROOTS.items() if v), key=lambda kv: -len(str(kv[1])))


def name(f):
    f = Path(f).resolve()
    for var, root in ROOTS:
        try:
            return var, f.relative_to(root).as_posix()
        except ValueError:
            pass
    raise SystemExit(f'{f} lies under none of the outside-data variables')


def files():
    """(group, path) of every file the candidate's training and scoring read."""
    import full_synth as fs
    import evaluate
    import test_fp_sets
    out = []
    ds = fs.Pictures(6, seed=27)
    out += [('train: film plates', f) for f in ds.plates]
    out += [('train: real captions', f) for row in ds.real for f in row]
    pools = json.loads(Path(os.environ['MASK_QUOTA']).read_text(encoding='utf-8'))
    out += [(f'train: pool {k}', f) for k, v in pools.items() for f in v]
    d = Path(os.environ['MASK_CLIPART_DIR'])
    out += [('train: Openclipart drawings', d / n) for n in json.loads((d / 'keep.json').read_text(encoding='utf-8'))]
    out.append(('train: Openclipart drawings', d / 'keep.json'))
    bank = Path(os.environ['MASK_OVERLAY_BANK'])
    out += [('train: overlay bank', f) for f in sorted(bank.rglob('*')) if f.is_file() and 'fonts' not in f.relative_to(bank).parts]
    out += [('train: overlay bank fonts', f) for f in sorted((bank / 'fonts').glob('*'))]
    out += [('train: logo bank', f) for f in sorted(Path(os.environ['MASK_LOGO_BANK']).glob('*.png'))]
    rt = Path(os.environ['MASK_REAL_TITLES'])
    out += [('train: real titles', f) for f in sorted(rt.rglob('*')) if f.is_file()]
    for g, fl in test_fp_sets.SETS.items():
        out += [(f'test: text-free {g}', f) for f in fl]
    for ds_name in evaluate.DEV + evaluate.DIAG:
        p = evaluate.LAB / ds_name
        out.append(('test: captions', p / 'alignment.json'))
        for row in json.loads((p / 'alignment.json').read_text(encoding='utf8')):
            if ds_name not in evaluate.DIAG and row['source'] in evaluate.FIT:
                continue
            k, t, fd = row['key'], row['time'], p / row['film']
            a = fd / f'glyph-alpha-{t}.png'
            out += [('test: captions', x) for x in (fd / f'caption-{t}.png', a if a.exists() else fd / f'authored-alpha-{t}.png',
                                                    fd / f'clean-{t}.png', p / 'labels' / (k + '.npz'),
                                                    p / 'visible' / (k + '.npz'), p / 'release' / (k + '.u8'))]
    ot = os.environ.get('TEXT_MASK_OVERLAY_TEST')
    if ot:
        out += [('test: overlay test', f) for f in sorted(Path(ot).rglob('*')) if f.is_file()]
    rtt = Path(os.environ['TEXT_MASK_REAL_TITLES']) / 'test2'
    out += [('test: real titles', f) for f in sorted(rtt.rglob('*')) if f.is_file()]
    seen, uniq, missing = set(), [], []
    for g, f in out:
        key = str(Path(f).resolve())
        if key in seen:
            continue
        seen.add(key)
        if Path(f).exists():
            uniq.append((g, Path(f)))
        else:
            missing.append((g, f))
    if missing:  # a manifest without them would not describe the data the model was made from
        for g, f in missing[:20]:
            print('missing:', g, f)
        raise SystemExit(f'{len(missing)} files the training or the tests read are missing; no manifest written')
    return uniq


def sha(f):
    h = hashlib.sha256()
    with open(f, 'rb') as fh:
        for b in iter(lambda: fh.read(1 << 20), b''):
            h.update(b)
    return h.hexdigest()


if '--check' in sys.argv:
    rows = [json.loads(ln) for ln in OUT.read_text(encoding='utf-8').splitlines() if ln.strip()]
    roots = dict(ROOTS)
    bad = 0
    for r in rows:
        f = roots[r['var']] / r['path'] if r['var'] in roots else None
        if f is None or not f.exists() or f.stat().st_size != r['bytes'] or sha(f) != r['sha256']:
            bad += 1
            print('differs or missing:', r['var'], r['path'])
    print(f'{len(rows)} files, {bad} missing or different')
    sys.exit(1 if bad else 0)

items = files()
with ThreadPoolExecutor(8) as ex:
    digests = list(ex.map(lambda gf: sha(gf[1]), items))
OUT.parent.mkdir(exist_ok=True)
groups = {}
with open(OUT, 'w', encoding='utf-8', newline='\n') as fh:
    for (g, f), h in zip(items, digests):
        var, rel = name(f)
        n = f.stat().st_size
        fh.write(json.dumps(dict(group=g, var=var, path=rel, bytes=n, sha256=h)) + '\n')
        c = groups.setdefault(g, [0, 0])
        c[0] += 1
        c[1] += n
total = [0, 0]
for g in sorted(groups):
    c, n = groups[g]
    total[0] += c
    total[1] += n
    print(f'{g:36s} {c:6d} files {n / 1e6:9.1f} MB')
print(f'{"all":36s} {total[0]:6d} files {total[1] / 1e6:9.1f} MB  -> {OUT}')
