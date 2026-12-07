"""Runs an experiment (REDESIGN.md section 7): a base recipe, arms (overrides) and seeds, one GPU run at a time.

  exp.py <config.json> [--table-only | --rescore]

--rescore scores the newest runs again with today's evaluate2.py and tier, keeping their training (a metric change
only: the trainer, its data and the tier's pictures unchanged since they ran, the tier repacked at most for its
metadata; nothing checks that), and prints the table.

config.json:
  {"name": "p0-backbone",                      the experiment's name, part of every run's
   "trainer": "backbone_check.py",             a training script in this folder: <out dir> then its arguments;
                                               it writes <out dir>/<checkpoint> and exits 0
   "checkpoint": "probe.pt",
   "base": {"--steps": 500, "--batch": 6},     arguments of every run
   "arms": {"control": {}, "lr3": {"--lr": 3e-3}},
   "seeds": [27, 28],                          passed as --seed
   "tier": "E:/.../eval2_tier",                evaluate2.py's packed quick tier
   "runs": "E:/.../runs"}                      where run folders go

   "noise_from": "p0-context",                 optional: an earlier experiment in the same <runs> whose seed pairs
                                               give the noise band for arms with one run (below)
   "target": ["blob_share_all"]}               optional: the metrics the experiment means to move (the adopt rule)

Before each run it checks that no python, ffmpeg or sunshine process holds the GPU (nvidia-smi; waits up to 2
minutes, then stops): CPU work such as a bank render does not hold a run back.
A run is not repeated when one with the same setup is scored under <runs>, in this experiment or another (audit 2
E6: its run.json and score.json are copied into this experiment's folder, marked reused_from): the same trainer and
arguments, the same code (paths.code_hash of the trainer and evaluate2.py: the scripts they import, so a commit or
an edit elsewhere changes nothing), the same data (the bank's manifest.json for a trainer that reads --bank, else
the TEXT_MASK_* variables and the contents of those that name a file) and the same packed tier (its manifests and
array sizes). So arms can be added to a config later.
A run's folder is <runs>/<date-time>-<name>-<arm>-s<seed>; it holds run.json (the config, the arm, the arguments, the
code and data state), the trainer's log and score.json from evaluate2.py.
Afterwards (or with --table-only, from the run folders already there) it writes <runs>/<name>-table.json and prints
each metric per arm, from the newest run of each arm and seed, with the decision rule against the arm named
"control". The noise band of a metric is the control pair's spread, never less than the metric's resolution (one
picture of a group, one element, one unit). Arms are compared in pairs (owner 12-03): a seed sets the training
pictures as well as the first weights, and the pictures decide most of what differs between seeds (the p0-seed-cross
run), so an arm's run is set against the control's run of the same seed. An arm is better (worse) when it beats
(loses to) the control in every pair by more than the noise band: the metric's step, or, when the config names a
noise_from experiment, the largest spread of the metric between that experiment's runs of one arm, if larger. Run
noise_from = an experiment whose arms differ only in the first weights on the same pictures (p0-seed-cross: up to
6 points of blob share), so the band is what remains of the noise once the pictures are paired; without it the
verdict is marked '(step only)'; it is also step only when the noise runs' setup (code, tier) is not the
control's, as a band measured on other code or another test says nothing of this one. With one pair the verdict is
marked 'one seed' and needs twice the band. An arm is adopted when it is better on a target metric and worse on none
(REDESIGN section 7; without "target" every metric is one).
Paired counts (P2, owner 12-05), shown beside the verdict: evaluate2 writes each run's results per picture, element
and line (score.detail.json), so an arm and its control of one seed are compared case by case: 'paired +b -w p' is
the cases the arm has right and the control wrong (b), the reverse (w), over the seeds both ran, and the two-sided
sign test's p of b against w. A difference of a few pictures that the verdict's one-picture step calls better shows
here as what it is (4 against 1: p 0.38).
"""
import datetime
import hashlib
import shutil
import json
import os
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import paths  # noqa: E402

PY = sys.executable
# metric -> True when higher is better
METRICS = {'element_recall': True, 'element_coverage': True, 'unit_recall': True, 'merge_rate': False,
           'merge_harmful_rate': False, 'merge_harmless_rate': False, 'split_rate': False,
           'synth_blob_share': False, 'blob_share_all': False, 'sep_found': False, 'sep_line_recall': False,
           'sep_glyph_recall': True, 'low_found': True, 'real_cell_recall': True, 'real_line_hit': True,
           'real_line_missed': False}
# Shown, never decide (owner 12-05): harmless merges cost nothing (owner 12-04: the units of one drawing take one
# plane), so merges decide by the harmful rate; the element coverage shows how near the line the recall's elements are.
# The separators: since 12-06 a line is not text, so lines found (protected) count against a run; the lines' and
# glyphs' pixel recall are shown beside it.
SHOWN = {'merge_rate', 'merge_harmless_rate', 'element_coverage', 'sep_line_recall', 'sep_glyph_recall'}
# The stability target (REDESIGN.md section 6): the largest gap between seeds of one arm, per metric. A metric whose
# step (one picture, element or unit) is past its limit cannot show the target and is reported 'too small'.
LIMITS = {'element_recall': 1., 'unit_recall': 1., 'merge_harmful_rate': 1., 'split_rate': 1., 'sep_found': 2.}
BLOB_LIMIT = 2.


def leftovers():
    """nvidia-smi's lines naming a python, ffmpeg or sunshine process on the GPU other than this one and its parent (a
    venv's python.exe on Windows is a launcher running the real interpreter as its child)."""
    out = subprocess.run(['nvidia-smi', '--query-compute-apps=pid,process_name', '--format=csv,noheader'],
                         capture_output=True, text=True).stdout
    mine = {str(os.getpid()), str(os.getppid())}
    left = []
    for ln in out.splitlines():
        pid, _, name = (c.strip() for c in ln.partition(','))
        if Path(name).name.lower() in ('python.exe', 'ffmpeg.exe', 'sunshine.exe') and pid not in mine:
            left.append(ln)
    return left


def wait_clean():
    for _ in range(7):
        left = leftovers()
        if not left:
            return
        time.sleep(20)
    raise SystemExit('leftover processes, not starting:\n' + '\n'.join(left))


def git_state(cfg):
    """(the commit, for the record; a hash of the code a run uses: the trainer, evaluate2.py and what they import at
    their top (the generator, imported inside the functions that render and pack, is keyed by the bank's and the
    tier's manifests), and of the backbone's weights)."""
    git = ['git', '-C', str(HERE), 'rev-parse', 'HEAD']
    commit = subprocess.run(git, capture_output=True, text=True).stdout.strip()
    h = hashlib.sha256((paths.code_hash(cfg['trainer'], 'evaluate2.py', nested=False)).encode())
    h.update(paths.BACKBONE.read_bytes())
    return commit, h.hexdigest()[:16]


def tier_state(tier):
    """A hash of the packed tier: its manifests and the sizes of its arrays."""
    h = hashlib.sha256()
    for f in sorted(Path(tier).iterdir()):
        h.update(f.name.encode() + (f.read_bytes() if f.suffix == '.json' else str(f.stat().st_size).encode()))
    return h.hexdigest()[:16]


def data_state(args):
    """The training data of a run's arguments: the bank seed's manifest (bank.py) for a trainer that reads --bank;
    else the TEXT_MASK_* variables and a hash of the contents of those that name a file."""
    if '--bank' in args:
        import bank
        seed = args.get('--data-seed', args['--seed'])
        m = bank.read_manifest(Path(args['--bank']) / f's{seed}')
        return dict(bank={k: m[k] for k in ('n', 'seed', 'split', 'code', 'sources')})
    env = {k: v for k, v in sorted(os.environ.items()) if k.startswith('TEXT_MASK_')}
    files = {k: hashlib.sha256(Path(v).read_bytes()).hexdigest()[:16] for k, v in env.items() if Path(v).is_file()}
    return dict(env=env, files=files)


def _plain(args):
    """Arguments with the trainer's defaults left out where they are spelled: --data-seed equal to --seed (so
    p1-seed-cross's d27 on seed 27 is p1-first's control on seed 27, audit 2 E6)."""
    if args and args.get('--data-seed') is not None and str(args['--data-seed']) == str(args.get('--seed')):
        return {k: v for k, v in args.items() if k != '--data-seed'}
    return args


def same_setup(r, trainer, args, code, data, tier):
    """Why run.json r is not the current setup ('' when it is)."""
    if r.get('config', {}).get('trainer') != trainer:
        return 'other trainer'
    if _plain(r.get('args')) != _plain(args):
        return 'other arguments'
    if r.get('code') != code:
        return 'other code'
    if r.get('data') != data:
        return 'other data'
    if r.get('tier') != tier:
        return 'other tier'
    return ''


def arm_args(cfg, arm, seed):
    return dict(cfg['base'], **cfg['arms'][arm], **{'--seed': seed})


def args_of(d):
    out = []
    for k, v in d.items():
        out += [k] if v is True else [] if v is False else [k, str(v)]
    return out


def run(cfg, arm, seed):
    runs = Path(cfg['runs'])
    runs.mkdir(parents=True, exist_ok=True)
    stamp = datetime.datetime.now().strftime('%Y%m%d-%H%M%S')
    out = runs / f"{stamp}-{cfg['name']}-{arm}-s{seed}"
    if out.exists():
        raise SystemExit(f'{out} exists')
    wait_clean()
    commit, code = git_state(cfg)
    a = arm_args(cfg, arm, seed)
    data = data_state(a)
    cmd = [PY, '-I', str(HERE / cfg['trainer']), str(out)] + args_of(a)
    t0 = time.time()
    with open(runs / (out.name + '.log'), 'w', encoding='utf-8') as log:
        rc = subprocess.run(cmd, stdout=log, stderr=subprocess.STDOUT, cwd=HERE).returncode
    if rc:
        raise SystemExit(f'{out.name}: trainer exited {rc}, see {out.name}.log')
    info = dict(config=cfg, arm=arm, seed=seed, args=a, commit=commit, code=code, data=data,
                tier=tier_state(cfg['tier']), train_s=round(time.time() - t0))
    (out / 'run.json').write_text(json.dumps(info), encoding='utf-8')
    wait_clean()
    ev = subprocess.run([PY, '-I', str(HERE / 'evaluate2.py'), 'score', cfg['tier'], str(out / cfg['checkpoint']),
                         str(out / 'score.json')], cwd=HERE, capture_output=True, text=True)
    if ev.returncode:
        raise SystemExit(f'{out.name}: evaluate2 failed:\n{ev.stdout[-2000:]}{ev.stderr[-2000:]}')
    print(out.name, 'scored', flush=True)


def scored(cfg, every=False):
    """(folder, run.json) of this experiment's scored runs (every experiment's with every), by the name in run.json
    (not the folder name alone, which another experiment's name may end with)."""
    out = []
    for p in sorted(Path(cfg['runs']).glob('*' if every else f"*-{cfg['name']}-*")):
        if (p / 'score.json').exists() and (p / 'run.json').exists():
            r = json.loads((p / 'run.json').read_text(encoding='utf-8'))
            if every or r['config']['name'] == cfg['name']:
                out.append((p, r))
    return out


def reuse(cfg, arm, seed, src, r):
    """A scored run of the same setup (another experiment's) taken into this one: its run.json and score.json."""
    stamp = datetime.datetime.now().strftime('%Y%m%d-%H%M%S')
    out = Path(cfg['runs']) / f"{stamp}-{cfg['name']}-{arm}-s{seed}"
    out.mkdir()
    (out / 'run.json').write_text(json.dumps(dict(r, config=cfg, arm=arm, reused_from=src.name)), encoding='utf-8')
    shutil.copy(src / 'score.json', out / 'score.json')
    if (src / 'score.detail.json').exists():
        shutil.copy(src / 'score.detail.json', out / 'score.detail.json')
    print(out.name, 'reuses', src.name, flush=True)


def newest(runs):
    """The newest of the (folder, run.json) pairs per arm and seed, oldest first."""
    last = {}
    for p, r in runs:
        last[(r['arm'], r['seed'])] = (p, r)  # folders sort by their date-time
    return sorted(last.values(), key=lambda pr: pr[0].name)


def resolution(s, m):
    """A metric's step in percent: one picture of its group, one element, one unit. The share over all pictures
    counts each picture once: a combined group (evaluate2.COMBINED) repeats its parts' (final audit 12-05)."""
    from evaluate2 import COMBINED
    if m.startswith('blob '):
        n = s.get('free_pictures', {}).get(m[5:])
    else:
        n = {'blob_share_all': sum(v for g, v in s.get('free_pictures', {}).items() if g not in COMBINED) or None,
             'synth_blob_share': s.get('synth_pictures', 300),
             'element_recall': s.get('elements'), 'sep_found': s.get('sep_lines'), 'low_found': s.get('low_lines'),
             'real_line_hit': s.get('real_lines'), 'real_line_missed': s.get('real_lines'),
             'real_cell_recall': s.get('real_lines')}.get(m, s.get('units'))
    return 100 / n if n else 0.


def val(s, m):
    return s['blob_share'].get(m[5:]) if m.startswith('blob ') else s.get(m)


def scores(cfg):
    """{arm: [score.json + run folder]} of an experiment's newest runs."""
    by = {}
    for p, r in newest(scored(cfg)):
        by.setdefault(r['arm'], []).append(json.loads((p / 'score.json').read_text(encoding='utf-8'))
                                           | {'run': p.name, 'seed': r['seed']})
    return by


def noise(cfg):
    """{metric: the largest seed spread over the arms} of the noise_from experiment, or {} without one or when its
    runs' code or tier is not that of this experiment's control runs (the band would be another setup's)."""
    if not cfg.get('noise_from'):
        return {}
    src = dict(cfg, name=cfg['noise_from'])
    setups = {(r['code'], r['tier']) for _, r in newest(scored(src))}
    mine = {(r['code'], r['tier']) for _, r in newest(scored(cfg)) if r['arm'] == 'control'}
    if len(setups) != 1 or setups != mine:
        print(f"noise_from {cfg['noise_from']}: its runs' code or tier is not the control's, the band is not used")
        return {}
    band = {}
    for ss in scores(src).values():
        for m in set(METRICS) | {f'blob {g}' for s in ss for g in s.get('blob_share', {})}:
            v = [x for x in (val(s, m) for s in ss) if isinstance(x, (int, float))]
            if len(v) >= 2:
                band[m] = max(band.get(m, 0.), max(v) - min(v))
    return band


def verdict(pairs, up, step, band):
    """The decision rule (module docstring) of an arm against the control: pairs of (arm, control) values, one per
    seed both ran; band the noise_from band of the metric or None."""
    sign = 1 if up else -1
    d = [sign * (a - c) for a, c in pairs]
    note = '' if band is not None else ' (step only)'
    band = max(step, band or 0.)
    if len(d) == 1:
        band, note = 2 * band, note + ' (one seed)'
    return ('better' if min(d) > band else 'worse' if max(d) < -band else 'same') + note


def sign_test(b, w):
    """The two-sided sign test's p: b cases one way, w the other, each as likely under no difference."""
    from math import comb
    n, k = b + w, min(b, w)
    return min(1., 2 * sum(comb(n, i) for i in range(k + 1)) / 2 ** n) if n else 1.


def cases(detail, m):
    """{case: right or not} of a run's score.detail.json for metric m (None when the detail does not hold it): a
    text-free or synthetic picture without a false blob, an element or a low-contrast line found."""
    from evaluate2 import BLOB, ELEMENT_COVER, COMBINED
    from elements import YES_C
    free, syn = detail.get('free'), detail.get('synth')
    if m == 'blob_share_all' and free:
        return {k: v < BLOB for k, v in enumerate(free['largest'])}
    if m.startswith('blob ') and free:
        groups = COMBINED.get(m[5:], (m[5:],))
        return {k: v < BLOB for k, (g, v) in enumerate(zip(free['group'], free['largest'])) if g in groups}
    if m == 'synth_blob_share' and syn:
        return {k: v < BLOB for k, v in enumerate(syn['largest'])}
    if m == 'element_recall' and syn:
        return {(r[0], r[1]): r[3] >= ELEMENT_COVER * r[2] for r in syn['elements']}
    if m == 'low_found' and detail.get('low'):
        return {k: s >= ELEMENT_COVER for k, (c, _, s) in enumerate(detail['low']) if c >= YES_C}
    return None


def paired(runs, arm_ss, ctl_ss, m):
    """(b, w, p) of metric m over the seeds both ran, from the runs' detail files; None when a run has none."""
    b = w = 0
    ctl = {s['seed']: s for s in ctl_ss}
    seen = False
    for s in arm_ss:
        if s['seed'] not in ctl:
            continue
        ds = []
        for x in (s, ctl[s['seed']]):
            f = runs / x['run'] / 'score.detail.json'
            ds.append(cases(json.loads(f.read_text(encoding='utf-8')), m) if f.exists() else None)
        if ds[0] is None or ds[1] is None or ds[0].keys() != ds[1].keys():
            return None
        seen = True
        b += sum(ds[0][k] and not ds[1][k] for k in ds[0])
        w += sum(ds[1][k] and not ds[0][k] for k in ds[0])
    return (b, w, round(sign_test(b, w), 4)) if seen else None


def stability(ss, metrics):
    """The stability target of one arm's seeds (REDESIGN.md section 6): {metric: (gap, limit, step, verdict)} for each
    deciding metric with a limit, and whether the target is met (no 'FAIL'; 'too small' does not count)."""
    out = {}
    for m in metrics:
        lim = BLOB_LIMIT if m.startswith('blob ') or m in ('synth_blob_share', 'blob_share_all') else LIMITS.get(m)
        v = [x for x in (val(s, m) for s in ss) if isinstance(x, (int, float))]
        if lim is None or m in SHOWN or len(v) < 2:
            continue
        gap, step = max(v) - min(v), max(resolution(s, m) for s in ss)
        out[m] = (round(gap, 2), lim, round(step, 2), 'too small' if step > lim else 'ok' if gap <= lim else 'FAIL')
    return out, bool(out) and all(r[3] != 'FAIL' for r in out.values())


def table(cfg):
    runs = Path(cfg['runs'])
    by = scores(cfg)
    groups = sorted({g for v in by.values() for s in v for g in s.get('blob_share', {})})
    metrics = dict(METRICS, **{f'blob {g}': False for g in groups})
    bands = noise(cfg)
    ctl = by.get('control', [])
    res = {}
    for arm, ss in by.items():
        res[arm] = {}
        for m, up in metrics.items():
            v = [val(s, m) for s in ss if val(s, m) is not None]
            if not v:
                continue
            row = dict(values=v, mean=round(sum(v) / len(v), 2))
            mine = {s['seed']: val(s, m) for s in ss if val(s, m) is not None}
            pairs = [(mine[s['seed']], val(s, m)) for s in ctl if val(s, m) is not None and s['seed'] in mine]
            if arm != 'control' and pairs and m not in SHOWN:
                row['verdict'] = verdict(pairs, up, max(resolution(s, m) for s in ss + ctl), bands.get(m))
                pc = paired(runs, ss, ctl, m)
                if pc:
                    row['paired'] = dict(zip(('better', 'worse', 'p'), pc))
            res[arm][m] = row
    target = set(cfg.get('target') or metrics) - SHOWN
    stab = {arm: stability(ss, metrics) for arm, ss in by.items()}
    for arm, rows in res.items():
        v = {m: r['verdict'].split()[0] for m, r in rows.items() if 'verdict' in r}
        if v:
            rows['adopt'] = any(v.get(m) == 'better' for m in target) and 'worse' not in v.values()
        if stab[arm][0]:
            rows['stability'] = dict(met=stab[arm][1], **{m: dict(zip(('gap', 'limit', 'step', 'verdict'), r))
                                                          for m, r in stab[arm][0].items()})
    (runs / f"{cfg['name']}-table.json").write_text(json.dumps(res, indent=1), encoding='utf-8')
    for arm, rows in res.items():
        print(arm, '(adopt)' if rows.get('adopt') else '')
        for m, r in rows.items():
            if m not in ('adopt', 'stability'):
                st = stab[arm][0].get(m)
                print(f"  {m:28s} {' '.join(f'{x:6.2f}' for x in r['values'])}  mean {r['mean']:6.2f}"
                      f"  {r.get('verdict', '')}{'  (shown)' if m in SHOWN else ''}"
                      f"{'  paired +{better} -{worse} p {p}'.format(**r['paired']) if 'paired' in r else ''}"
                      f"{f'  seed gap {st[0]:.2f} / {st[1]:.0f}: {st[3]}' if st else ''}")
        if stab[arm][0]:
            print(f"  stability target: {'MET' if stab[arm][1] else 'NOT MET'}")


def score_again(cfg, p, code):
    """One run folder scored by today's evaluate2.py on the experiment's tier (audit 5 F3: not the tier stored in the
    run, which left a run of a moved experiment unscored); its run.json takes today's code hash and that tier and its
    state, the old code kept as rescored_from. A reused run takes its source's new score (the source scored again
    first if it is not yet)."""
    r = json.loads((p / 'run.json').read_text(encoding='utf-8'))
    tier = cfg['tier']
    if r['code'] == code and r['config']['tier'] == tier and r.get('tier') == tier_state(tier):
        return r
    if r.get('reused_from'):
        src = Path(cfg['runs']) / r['reused_from']
        rs = score_again(cfg, src, code)
        shutil.copy(src / 'score.json', p / 'score.json')
        if (src / 'score.detail.json').exists():
            shutil.copy(src / 'score.detail.json', p / 'score.detail.json')
        new = dict(r, code=rs['code'], tier=rs['tier'], config=dict(r['config'], tier=tier), rescored_from=r['code'])
    else:
        wait_clean()
        ev = subprocess.run([PY, '-I', str(HERE / 'evaluate2.py'), 'score', tier,
                             str(p / r['config']['checkpoint']), str(p / 'score.json')], cwd=HERE,
                            capture_output=True, text=True)
        if ev.returncode:
            raise SystemExit(f'{p.name}: evaluate2 failed:\n{ev.stdout[-2000:]}{ev.stderr[-2000:]}')
        new = dict(r, code=code, tier=tier_state(tier), config=dict(r['config'], tier=tier), rescored_from=r['code'])
    (p / 'run.json').write_text(json.dumps(new), encoding='utf-8')
    print(p.name, 'scored again', flush=True)
    return new


def main():
    cfg = json.loads(Path(sys.argv[1]).read_text(encoding='utf-8'))
    if '--rescore' in sys.argv:
        # a metric change (owner 12-04: units judged on their ink cells; merges split by drawing): the newest runs
        # keep their training and are scored again. Only when evaluate2.py and the tier's metadata alone changed
        # since they ran; the caller vouches for that.
        _, code = git_state(cfg)
        for p, _ in newest(scored(cfg)):
            score_again(cfg, p, code)
    elif '--table-only' not in sys.argv:
        have = newest(scored(cfg))
        _, code = git_state(cfg)
        tier = tier_state(cfg['tier'])
        for arm in cfg['arms']:
            for seed in cfg['seeds']:
                a = arm_args(cfg, arm, seed)
                data = data_state(a)
                done = [(p, r) for p, r in have if r['arm'] == arm and r['seed'] == seed]
                why = same_setup(done[-1][1], cfg['trainer'], a, code, data, tier) if done else 'none'
                if not why:
                    print(done[-1][0].name, 'already scored with this setup, kept', flush=True)
                    continue
                if done:
                    print(done[-1][0].name, f'not kept ({why}), running again', flush=True)
                same = [(p, r) for p, r in scored(cfg, every=True)
                        if not same_setup(r, cfg['trainer'], a, code, data, tier)]
                if same:
                    reuse(cfg, arm, seed, *same[-1])
                else:
                    run(cfg, arm, seed)
    table(cfg)


if __name__ == '__main__':
    main()
