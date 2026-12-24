"""Profile the isolated Focus plan with TensorRT and optionally Nsight Systems."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess

from build_focus_rvm import shapes


def run(command, log):
    with log.open('w', encoding='utf-8') as stream:
        result = subprocess.run(command, stdout=stream, stderr=subprocess.STDOUT)
    if result.returncode:
        raise SystemExit(f'{command[0]} failed. See {log}')
    for line in log.read_text(encoding='utf-8', errors='replace').splitlines():
        if 'GPU Compute Time: min' in line:
            print(log.stem, line.split('GPU Compute Time: ')[-1])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('plan', type=Path)
    parser.add_argument('output', type=Path, help='New directory for timings and traces')
    parser.add_argument('--width', type=int, default=640)
    parser.add_argument('--height', type=int, default=360)
    parser.add_argument('--trtexec', default='trtexec')
    parser.add_argument('--nsys', help='Optional path to Nsight Systems CLI')
    args = parser.parse_args()
    if max(args.width, args.height) != 640 or min(args.width, args.height) < 1:
        parser.error('Supply the fitted RVM shape with a 640-pixel long edge.')
    plan = args.plan.resolve(strict=True)
    if hashlib.sha256(plan.read_bytes()).digest() != plan.with_suffix('.sha256').read_bytes():
        parser.error('Focus plan checksum mismatch.')
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    base = [args.trtexec, f'--loadEngine={plan}',
            '--shapes=' + shapes(max(160, args.height), max(160, args.width))]

    # TensorRT 11 enables CUDA graphs by default. The host calls enqueueV3
    # for RVM and launches DAV2 as a graph. Keep both isolated timings.
    run(base + ['--warmUp=300', '--duration=2'], out / 'graph.log')
    profile = out / 'layers.json'
    run(base + ['--noCudaGraph', '--warmUp=300', '--duration=2',
                '--separateProfileRun', f'--exportProfile={profile}'], out / 'enqueue.log')
    rows = [r for r in json.loads(profile.read_text()) if 'averageMs' in r]
    print('Slowest TensorRT layers in the instrumented pass')
    for row in sorted(rows, key=lambda r: r['averageMs'], reverse=True)[:12]:
        print(f"{row['averageMs'] * 1000:7.2f} us  {row['name']}")

    if args.nsys:
        # Trace only this child process tree. No desktop or capture session.
        run([args.nsys, 'profile', '--sample=none', '--cpuctxsw=none',
             '--trace=cuda,nvtx', '--cuda-trace-scope=process-tree',
             f'--output={out / "rvm"}', *base, '--noCudaGraph',
             '--warmUp=30', '--duration=0', '--iterations=40'], out / 'trace.log')
        print(out / 'rvm.nsys-rep')


if __name__ == '__main__':
    main()
