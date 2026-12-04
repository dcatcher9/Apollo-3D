"""Runs an experiment (REDESIGN.md section 7): a base recipe, arms (overrides) and seeds, one GPU run at a time.

  exp.py <config.json> [--table-only]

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

   "noise_from": "p0-context"}                 optional: an earlier experiment in the same <runs> whose seed pairs
                                               give the noise band for arms with one run (below)

Before each run it checks that no python, ffmpeg or sunshine process is left (waits up to 2 minutes, then stops).
An arm and seed already scored under <runs> is kept, not run again, so arms can be added to a config later, but only
when that run had the same arguments, the same code (commit and uncommitted .py changes under tools/text_mask) and
the same data (the MASK_* and TEXT_MASK_* variables, and the contents of those that name a file).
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
verdict is marked '(step only)'. With one pair the verdict is marked 'one seed' and needs twice the band.
"""
import datetime
import hashlib
import json
import os
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
PY = sys.executable
# metric -> True when higher is better
METRICS = {'element_recall': True, 'unit_recall': True, 'merge_rate': False, 'split_rate': False,
           'synth_blob_share': False, 'blob_share_all': False}


def leftovers():
    """Lines of tasklist naming a python, ffmpeg or sunshine process other than this one and its parent (a venv's
    python.exe on Windows is a launcher running the real interpreter as its child)."""
    out = subprocess.run(['tasklist', '/fo', 'csv', '/nh'], capture_output=True, text=True).stdout.lower()
    mine = {str(os.getpid()), str(os.getppid())}
    left = []
    for ln in out.splitlines():
        cols = [c.strip('"') for c in ln.split('","')]
        if len(cols) > 1 and cols[0] in ('python.exe', 'ffmpeg.exe', 'sunshine.exe') and cols[1] not in mine:
            left.append(ln)
    return left


def wait_clean():
    for _ in range(7):
        left = leftovers()
        if not left:
            return
        time.sleep(20)
    raise SystemExit('leftover processes, not starting:\n' + '\n'.join(left))


def git_state():
    git = ['git', '-C', str(HERE)]
    commit = subprocess.run(git + ['rev-parse', 'HEAD'], capture_output=True, text=True).stdout.strip()
    diff = subprocess.run(git + ['diff', '--ignore-submodules=all', 'HEAD', '--', '*.py'], capture_output=True).stdout
    new = subprocess.run(git + ['ls-files', '--others', '--exclude-standard', '--', '*.py'],
                         capture_output=True, text=True).stdout.splitlines()
    h = hashlib.sha256(diff)
    for f in sorted(new):
        p = HERE / f
        if p.is_file():
            h.update(f.encode() + p.read_bytes())
    return commit, h.hexdigest()[:16]


def data_state():
    """The MASK_* and TEXT_MASK_* variables, and a hash of the contents of those that name a file."""
    env = {k: v for k, v in sorted(os.environ.items()) if k.startswith(('MASK_', 'TEXT_MASK_'))}
    files = {k: hashlib.sha256(Path(v).read_bytes()).hexdigest()[:16] for k, v in env.items() if Path(v).is_file()}
    return dict(env=env, files=files)


def same_setup(r, args, commit, dirty, data):
    """Why run.json r is not the current setup ('' when it is)."""
    if r.get('args') != args:
        return 'other arguments'
    if (r.get('commit'), r.get('uncommitted')) != (commit, dirty):
        return 'other code'
    if r.get('data') != data:
        return 'other data'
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
    commit, dirty = git_state()
    data = data_state()
    a = arm_args(cfg, arm, seed)
    cmd = [PY, '-I', str(HERE / cfg['trainer']), str(out)] + args_of(a)
    t0 = time.time()
    with open(runs / (out.name + '.log'), 'w', encoding='utf-8') as log:
        code = subprocess.run(cmd, stdout=log, stderr=subprocess.STDOUT, cwd=HERE).returncode
    if code:
        raise SystemExit(f'{out.name}: trainer exited {code}, see {out.name}.log')
    info = dict(config=cfg, arm=arm, seed=seed, args=a, commit=commit, uncommitted=dirty, data=data,
                train_s=round(time.time() - t0))
    (out / 'run.json').write_text(json.dumps(info), encoding='utf-8')
    wait_clean()
    code = subprocess.run([PY, '-I', str(HERE / 'evaluate2.py'), 'score', cfg['tier'], str(out / cfg['checkpoint']),
                           str(out / 'score.json')], cwd=HERE, capture_output=True, text=True)
    if code.returncode:
        raise SystemExit(f'{out.name}: evaluate2 failed:\n{code.stdout[-2000:]}{code.stderr[-2000:]}')
    print(out.name, 'scored', flush=True)


def scored(cfg):
    """(folder, run.json) of this experiment's scored runs, by the name in run.json (not the folder name alone,
    which another experiment's name may end with)."""
    out = []
    for p in sorted(Path(cfg['runs']).glob(f"*-{cfg['name']}-*")):
        if (p / 'score.json').exists() and (p / 'run.json').exists():
            r = json.loads((p / 'run.json').read_text(encoding='utf-8'))
            if r['config']['name'] == cfg['name']:
                out.append((p, r))
    return out


def newest(runs):
    """The newest of the (folder, run.json) pairs per arm and seed, oldest first."""
    last = {}
    for p, r in runs:
        last[(r['arm'], r['seed'])] = (p, r)  # folders sort by their date-time
    return sorted(last.values(), key=lambda pr: pr[0].name)


def resolution(s, m):
    """A metric's step in percent: one picture of its group, one element, one unit."""
    if m.startswith('blob '):
        n = s.get('free_pictures', {}).get(m[5:])
    else:
        n = {'blob_share_all': sum(s.get('free_pictures', {}).values()) or None,
             'synth_blob_share': s.get('synth_pictures', 300),
             'element_recall': s.get('elements')}.get(m, s.get('units'))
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
    """{metric: the largest seed spread over the arms} of the noise_from experiment, or {} without one."""
    if not cfg.get('noise_from'):
        return {}
    band = {}
    for ss in scores(dict(cfg, name=cfg['noise_from'])).values():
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
            if arm != 'control' and pairs:
                row['verdict'] = verdict(pairs, up, max(resolution(s, m) for s in ss + ctl), bands.get(m))
            res[arm][m] = row
    (runs / f"{cfg['name']}-table.json").write_text(json.dumps(res, indent=1), encoding='utf-8')
    for arm, rows in res.items():
        print(arm)
        for m, r in rows.items():
            print(f"  {m:28s} {' '.join(f'{x:6.2f}' for x in r['values'])}  mean {r['mean']:6.2f}"
                  f"  {r.get('verdict', '')}")


def main():
    cfg = json.loads(Path(sys.argv[1]).read_text(encoding='utf-8'))
    if '--table-only' not in sys.argv:
        have = newest(scored(cfg))
        commit, dirty = git_state()
        data = data_state()
        for arm in cfg['arms']:
            for seed in cfg['seeds']:
                done = [(p, r) for p, r in have if r['arm'] == arm and r['seed'] == seed]
                why = same_setup(done[-1][1], arm_args(cfg, arm, seed), commit, dirty, data) if done else 'none'
                if not why:
                    print(done[-1][0].name, 'already scored with this setup, kept', flush=True)
                    continue
                if done:
                    print(done[-1][0].name, f'not kept ({why}), running again', flush=True)
                run(cfg, arm, seed)
    table(cfg)


if __name__ == '__main__':
    main()
