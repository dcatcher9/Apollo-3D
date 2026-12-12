"""Regression checks for text-free evaluation and training/test isolation."""
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

import cv2
import numpy as np

import elements as E
import evaluate2
import picture_similarity as similarity
import split_pools


class Similarity(unittest.TestCase):
    def test_screen_matches_brute_force_without_modifying_inputs(self):
        rng = np.random.default_rng(7)
        query = rng.uniform(0, 255, (27, 48)).astype(np.float32)
        others = rng.uniform(0, 255, (800, 27, 48)).astype(np.float32)
        others[::2] = query
        others[::4, 0, 0] = query[0, 0] + 30
        others[1::10] = query - 4
        before = others.copy()
        d = np.abs(others - query).max((1, 2))
        for t in [12., 30.]:
            indices, distances = similarity.matches(query, others, t)
            np.testing.assert_array_equal(indices, np.flatnonzero(d < t))
            np.testing.assert_array_equal(distances, d[indices])
            np.testing.assert_array_equal(others, before)

    def test_grouping_is_transitive_and_strict(self):
        th = np.broadcast_to(np.float32([0, 40, 20, 70])[:, None, None], (4, 27, 48))
        a, b, c, d = split_pools.groups(th)
        self.assertEqual(a, b)
        self.assertEqual(a, c)
        self.assertNotEqual(a, d)

    def test_thumbnail_matches_host_shape_and_rounding(self):
        for h, w in ((931, 500), (140, 332)):
            rgb = np.random.default_rng(19).integers(0, 256, (h, w, 3), dtype=np.uint8)
            ref = cv2.resize(E.net_picture(rgb).mean(2).astype(np.float32), (48, 27), interpolation=cv2.INTER_AREA)
            np.testing.assert_array_equal(similarity.thumbnail(rgb), ref)


class Packing(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.manifest = self.root / 'free-inputs.json'
        self.out = self.root / 'tier'

    def picture(self, name, level, shape=(160, 90)):
        f = str(self.root / name)
        self.assertTrue(cv2.imwrite(f, np.full((*shape, 3), level, np.uint8)))
        return f

    def pack(self, files, exclude=()):
        self.manifest.write_text(json.dumps(files))
        skip = self.root / 'skip.json'
        skip.write_text(json.dumps(exclude))
        with patch.dict(os.environ, TEXT_MASK_EVAL_FREE=str(self.manifest), TEXT_MASK_EVAL_EXCLUDE=str(skip)):
            evaluate2.pack(self.out, ('free',))

    def test_pack_preserves_native_images_and_finds_nearest_across_groups(self):
        a, b, c, d = [self.picture(f'{k}.png', k) for k in (0, 14, 7, 11)]
        other = self.picture('wide.png', 190, (90, 210))
        with patch.object(evaluate2, 'read_rgb', wraps=similarity.read_rgb) as read:
            self.pack({'one': [a, b], 'two': [c, d, other, 'missing.jpg']}, ['missing.jpg'])
        self.assertEqual(read.call_count, 5)
        self.assertEqual(json.loads((self.out / 'manifest_free.json').read_text())['pictures'], 3)
        repeats = json.loads((self.out / 'free_repeats.json').read_text())
        self.assertEqual([(r['file'], r['same_as']) for r in repeats], [(c, a), (d, b)])
        packed = evaluate2._Maps(self.out, 'free', 'rgb')
        for i, path in enumerate((a, b, other)):
            rgb = similarity.read_rgb(path)
            np.testing.assert_array_equal(evaluate2._native(self.out, 'free', i), rgb)
            np.testing.assert_array_equal(packed[i], E.net_picture(rgb))

    def test_empty_or_failed_repack_has_no_success_manifest(self):
        self.pack({'one': [self.picture('original.png', 48)]})
        with self.assertRaisesRegex(ValueError, 'no text-free'):
            self.pack({'one': []})
        self.assertFalse((self.out / 'manifest_free.json').exists())
        with self.assertRaises(FileNotFoundError):
            self.pack({'one': [str(self.root / 'missing.jpg')]})
        self.assertFalse((self.out / 'manifest_free.json').exists())

    def test_cross_pool_copies_follow_first_side_and_holdout_is_excluded(self):
        def name(side):
            return next(f'{i}.jpg' for i in range(1000) if split_pools.side(f'{i}.jpg') == side)

        a, b = [self.picture(name(s), 80) for s in ('train', 'test')]
        banned = self.picture('near.jpg', 196)
        self.manifest.write_text(json.dumps({'ref': [self.picture('held.png', 190)]}))
        (self.root / 'pools.json').write_text(json.dumps({'2d': [a], 'dense': [b, banned]}))
        (self.root / 'keep.json').write_text('[]')
        with patch.dict(os.environ, TEXT_MASK_WORK=str(self.root), TEXT_MASK_CLIPART=str(self.root),
                        TEXT_MASK_POOLS=str(self.root)), patch.object(sys, 'argv', ['split_pools.py', str(self.manifest)]):
            split_pools.main()
            path = self.root / 'pools_split.json'
            result = json.loads(path.read_text())
            self.assertEqual(result['train']['2d'], [a])
            self.assertEqual(result['train']['dense'], [b])
            self.assertEqual(result['dropped'], [banned])
            self.manifest.write_text('{}')
            with self.assertRaisesRegex(SystemExit, 'nonempty'):
                split_pools.main()
            self.assertEqual(json.loads(path.read_text()), result)
