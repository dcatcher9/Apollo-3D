"""CPU checks for the Simple model's scoring and reviewed-label pipeline."""
import json
import runpy
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import cv2
import numpy as np
import torch

import model2
import paths
import simple
from elements import CUT
from scoring_nets import named_nets, scoring_state
from simple_bank import finish_bank, read_bank, scope_exclusions


class Scoring(unittest.TestCase):
    def test_validate_all_names_before_loading(self):
        for args in ([], ['a'], ['=missing'], ['a= '], ['a=one', 'a=two']):
            with self.subTest(args=args), self.assertRaises(SystemExit):
                list(named_nets(args, torch.device('cpu')))

    def test_scoring_drops_optimizer_and_keeps_probe_arguments(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / 'resume.pt'
            torch.save(dict(model={'w': torch.ones(2)}, kind='probe', args={'context': 'none'},
                            optimizer=torch.zeros(16), rng=torch.get_rng_state()), path)
            state = scoring_state(path)
            self.assertEqual(set(state), {'kind', 'args', 'model'})
            self.assertEqual(state['args']['context'], 'none')
            self.assertEqual(state['model']['w'].device.type, 'cpu')

    def test_packaged_simple_checkpoint_with_equals_in_path(self):
        dev = torch.device('cpu')
        with tempfile.TemporaryDirectory() as folder, patch.object(model2, 'load', simple.load):
            path = Path(folder) / 'step=4800.pt'
            path.write_bytes(paths.SIMPLE_CHECKPOINT.read_bytes())
            actual = dict(named_nets([f'base={path}'], dev))['base']
            expected = simple.load(torch.load(path, map_location=dev, weights_only=True), dev)
            self.assertFalse(actual.training)
            for key, tensor in expected.state_dict().items():
                self.assertTrue(torch.equal(actual.state_dict()[key], tensor), key)
            rgb = torch.randint(256, (64, 96, 3), dtype=torch.uint8)
            np.testing.assert_array_equal(expected.shown_native(rgb), actual.shown_native(rgb))


class ReviewedBank(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.bank = self.root / 'mix' / 's27'
        self.bank.mkdir(parents=True)
        self.parts = self.root / 'scope_train'
        self.parts.mkdir()
        self.annotations = self.parts / 'part_0.json'
        self.annotations.write_text(json.dumps({'ignore': {'0': 'all', '2': [1]}}))
        (self.root / 'scope_test.json').write_text('[0]')
        free = self.root / 'eval2_tier'
        free.mkdir()
        (free / 'free.json').write_text(json.dumps([{'file': str(self.bank / '000003.png')}]))
        rng = np.random.default_rng(3)
        index = []
        for k in range(5):
            image = rng.integers(0, 256, (32, 32, 3), dtype=np.uint8)
            if k == 0:
                test_image = image
            self.assertTrue(cv2.imwrite(str(self.bank / f'{k:06d}.png'), test_image if k == 1 else image))
            stroke = np.full((32, 32), CUT, np.uint8)
            blank = np.zeros_like(stroke)
            np.savez(self.bank / f'{k:06d}.npz', stroke=stroke, lo=stroke, hi=stroke, ignore=blank,
                     element=np.ones_like(stroke), icon=blank, lone=blank, in_unit=np.ones((8, 8), np.uint8),
                     wordless=blank, point_element=[1], ignored=[False], deco=blank, deco_piece=blank, deco_ignore=blank)
            index.append([k, 'photo/text', str(k)])
        self.man = dict(n=len(index), shapes=[0] * len(index))
        finish_bank(self.bank, self.man, index)

    def script(self, name, *args):
        path = str(paths.HERE / 'simple' / (name + '.py'))
        with patch.object(paths, 'SIMPLE_LABELS', self.root), patch.object(paths, 'p1', return_value=self.root), \
                patch.object(paths, 'research', return_value=self.root), patch.object(sys, 'path', sys.path.copy()), \
                patch.object(sys, 'argv', [path, *map(str, args)]):
            runpy.run_path(path, run_name='__main__')

    def apply(self):
        self.script('scope_apply', 'train', self.bank.parent, self.root / 'scoped')

    def test_scope_changes_identity_and_excludes_renamed_test_copies(self):
        self.apply()
        scoped = self.root / 'scoped/s27'
        man, _ = read_bank(scoped)
        self.assertNotEqual(man, read_bank(self.bank)[0])
        self.assertEqual(man['scope']['mode'], 'train')
        with np.load(scoped / '000002.npz') as changed, np.load(self.bank / '000002.npz') as original:
            self.assertTrue(np.all(original['stroke'] == CUT))
            self.assertTrue(np.all((changed['stroke'] > 5) & (changed['stroke'] < CUT)))
            self.assertTrue(changed['ignored'].all())
        self.script('scope_no', scoped.parent, self.root / 'final')
        man, index = read_bank(self.root / 'final/s27')
        self.assertEqual(man['n'], 2)
        self.assertEqual([row[2] for row in index], ['2', '4'])

    def test_stale_annotations_do_not_publish_a_bank(self):
        self.annotations.write_text(json.dumps({'ignore': {'1': [99]}}))
        with self.assertRaisesRegex(ValueError, 'lacks annotated elements'):
            self.apply()
        self.assertFalse((self.root / 'scoped/s27/manifest.json').exists())

    def test_labels_must_still_match_between_scope_steps(self):
        self.apply()
        self.annotations.write_text(json.dumps({'ignore': {'0': 'all'}}))
        with self.assertRaisesRegex(ValueError, 'scope labels changed'):
            self.script('scope_no', self.root / 'scoped', self.root / 'final')

    def test_changed_index_and_duplicate_reviews_are_rejected(self):
        (self.bank / 'index.json').write_text('[]')
        with self.assertRaisesRegex(ValueError, 'index differs'):
            read_bank(self.bank)
        (self.parts / 'part_1.json').write_bytes(self.annotations.read_bytes())
        with self.assertRaisesRegex(ValueError, 'duplicate'):
            scope_exclusions(self.root, 'train', 5)

    def test_teacher_mix_preserves_reviewed_labels_and_records_line_policy(self):
        (self.root / 'teach_audit').mkdir()
        (self.root / 'teach_audit/part_0.json').write_text(json.dumps(dict(wrong=[0], mixed=[1], seen=5)))
        (self.bank / 'stats.json').write_text(json.dumps([dict(kind='photo', text=1, lines=0)] * 5))
        self.bank.parent.rename(self.root / 'teach_all')
        self.script('teach_mix', self.root / 'mixed', 'nl')
        out = self.root / 'mixed/s27'
        man, index = read_bank(out)
        self.assertTrue(man['no_lines'])
        for n, source, stem in index:
            with np.load(out / f'{n:06d}.npz') as z:
                self.assertTrue(z['deco_ignore'].all())
                self.assertTrue(np.all(z['stroke'] == {'0': 0, '1': CUT // 2}.get(stem, CUT)))
