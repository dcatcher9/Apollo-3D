"""Shared handling of indexed real and teacher banks used by the Simple mask model."""
import hashlib
import json

import cv2
import numpy as np

from bank import manifest_shapes, read_manifest
from elements import CUT


def check_index(folder, man, index):
    manifest_shapes(man, folder)
    if not isinstance(index, list) or len(index) != man['n'] or any(
            not isinstance(row, list) or len(row) != 3 or type(row[0]) is not int or row[0] != n
            for n, row in enumerate(index)):
        raise ValueError(f'{folder}: expected one ordered index entry per item')


def read_bank(folder):
    man = read_manifest(folder)
    data = (folder / 'index.json').read_bytes()
    if 'index_sha256' in man and hashlib.sha256(data).hexdigest() != man['index_sha256']:
        raise ValueError(f'{folder}: index differs from the completed bank')
    index = json.loads(data)
    check_index(folder, man, index)
    return man, index


def finish_bank(folder, man, index, **changes):
    """Publish the manifest last. Label edits must change the identity used by train2 on resume."""
    check_index(folder, man, index)
    data = json.dumps(index, ensure_ascii=False).encode('utf-8')
    (folder / 'index.json').write_bytes(data)
    updated = dict(man, **changes, index_sha256=hashlib.sha256(data).hexdigest())
    pending = folder / 'manifest.json.tmp'
    pending.write_text(json.dumps(updated, ensure_ascii=False), encoding='utf-8')
    pending.replace(folder / 'manifest.json')


def label_digest(labels):
    data = json.dumps(labels, sort_keys=True, separators=(',', ':')).encode()
    return hashlib.sha256(data).hexdigest()


def ignore_strokes(labels, marked):
    """Keep excluded pixels between the training loss's negative and positive thresholds."""
    ignored = CUT // 2
    if not 5 < ignored < CUT:
        raise ValueError('no valid intermediate stroke value')
    for key in ('stroke', 'lo', 'hi'):
        labels[key][marked] = ignored
    margin = cv2.dilate(marked.astype(np.uint8), np.ones((5, 5), np.uint8))
    labels['ignore'] = np.maximum(labels['ignore'], margin)


def clear_text(labels):
    for key in ('stroke', 'lo', 'hi', 'ignore', 'element', 'in_unit', 'icon', 'lone'):
        labels[key].fill(0)
    labels['wordless'].fill(255)


def scope_exclusions(folder, mode, count):
    entries = {}
    for f in sorted((folder / ('scope_' + mode)).glob('part_*.json')):
        part = json.loads(f.read_text(encoding='utf-8'))
        rows = part['frames'] if mode == 'held' else part['ignore']
        for key, value in rows.items():
            n = int(key)
            if n in entries or not 0 <= n < count:
                raise ValueError(f'{f}: duplicate or unknown item {n}')
            entries[n] = value['ignore'] if mode == 'held' else value
    if not entries:
        raise ValueError(f'no {mode} annotations found in {folder}')
    return {n: ids for n, ids in entries.items() if ids}
