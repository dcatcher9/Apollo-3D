from contextlib import nullcontext
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

import torch
import numpy as np
import cv2
import simple
import bank
import train2


class Integrity(unittest.TestCase):
    def test_hard_ground_identity(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            hard = root / 'hard.json'
            hard.write_text('{}')
            with patch.object(bank.paths, 'outside', return_value=root / 'unused'), \
                 patch.object(bank.paths, 'pools', return_value=root), \
                 patch.object(bank.paths, 'fonts', return_value=root / 'unused'), \
                 patch.dict(os.environ, TEXT_MASK_HARD_GROUNDS=str(hard)):
                manifest = bank.setup()
                folder = root / 's27'
                folder.mkdir()
                raw = json.dumps(dict(manifest, seed=27))
                (folder / 'manifest.json').write_text(raw)
                hard.write_text('{"live":[]}')
                with patch.object(sys, 'argv', ['bank.py', 'render', tmp, '--seed', '27', '--n', '1']):
                    with self.assertRaisesRegex(SystemExit, 'sources'):
                        bank.main()
                self.assertEqual((folder / 'manifest.json').read_text(), raw)

    def test_incomplete_pair(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            (folder / '000000.npz').touch()
            self.assertFalse(bank.item_ready(folder, 0))
            (folder / '000000.png').touch()
            self.assertFalse(bank.item_ready(folder, 0))
            png, labels = folder / '000000.png', folder / '000000.npz'
            shape = bank.E.SHAPES[0]
            pixels = np.zeros(shape, np.uint8)
            data = dict.fromkeys(bank.PIXEL_LABELS, pixels)
            data.update(dict.fromkeys(('in_unit', 'wordless'), pixels[::4, ::4]))
            data.update(dict.fromkeys(('gy', 'gx', 'alpha', 'ignored', 'point_element', 'weight'),
                                      np.zeros(bank.POINTS, np.float32)))
            data.update(native=np.array(shape), colour=np.zeros((bank.POINTS, 17, 3), np.uint8))
            (folder / 'manifest.json').write_text('{"n": 1, "shapes": [0]}')
            self.assertTrue(cv2.imwrite(str(png), np.zeros((*shape, 3), np.uint8)))
            np.savez_compressed(labels, **data)
            self.assertTrue(bank.item_ready(folder, 0))
            self.assertEqual(bank.verify(folder), 1)
            labels.write_bytes(labels.read_bytes()[:-30])
            with self.assertRaisesRegex(OSError, '000000.npz'):
                bank.verify(folder)
            data['stroke'] = pixels[:10]
            np.savez_compressed(labels, **data)
            with self.assertRaisesRegex(OSError, '000000.npz.*stroke'):
                bank.verify(folder)
            self.assertTrue(cv2.imwrite(str(png), np.zeros((8, 8, 3), np.uint8)))
            with self.assertRaisesRegex(OSError, '000000.png'):
                bank.verify(folder)

    def test_resume_after_interrupted_pair_publication(self):
        pixels = np.zeros(bank.E.SHAPES[0], np.uint8)
        item = dict.fromkeys(('stroke_net', 'ignore_net', 'element_net', 'icon_net',
                              'deco_net', 'deco_ignore', 'lone_net'), pixels)
        item.update(rgb=np.zeros((*pixels.shape, 3), np.uint8), stroke=pixels, ignore=pixels,
                    element=pixels, wordless=pixels[::4, ::4], in_unit=pixels[::4, ::4])
        with tempfile.TemporaryDirectory() as tmp, patch.dict(bank._DS, {27: [item]}):
            folder = Path(tmp)
            job = (folder, 27, 0, pixels.shape)
            replace = Path.replace

            def interrupt(path, target):
                if path.suffix == '.npz':
                    raise OSError('interrupted')
                return replace(path, target)

            with patch.object(Path, 'replace', interrupt), self.assertRaisesRegex(OSError, 'interrupted'):
                bank.render(job)
            self.assertTrue((folder / '000000.png').is_file())
            self.assertFalse((folder / '000000.npz').exists())
            self.assertEqual(bank.render(job), 1)
            self.assertEqual(bank.render(job), 0)
            (folder / '000000.npz').write_bytes(b'broken')
            self.assertEqual(bank.render(job), 1)
            self.assertTrue(bank.item_ready(folder, 0))

    def test_hard_example_values_and_gradients(self):
        rng = torch.Generator().manual_seed(27)
        for fraction in (0., .01, .4, 1.):
            labelled = torch.rand((2, 32, 32), generator=rng) < fraction
            ground = ~labelled & (torch.rand(labelled.shape, generator=rng) > .1)
            for cost in (torch.rand(labelled.shape, generator=rng), torch.ones(labelled.shape)):
                cost.requires_grad_()
                n, candidates = int(labelled.sum()), cost[ground]
                k = min(len(candidates), max(simple.GROUND * n, int(simple.FLOOR * len(candidates))))
                expected = ((cost * labelled).sum() + candidates.topk(k).values.sum()) / max(1, n + k)
                actual = simple.balanced(cost, labelled, ground)
                torch.testing.assert_close(actual, expected)
                torch.testing.assert_close(torch.autograd.grad(actual, cost), torch.autograd.grad(expected, cost))

    def test_batch_contract(self):
        for batch, n in [(0, 0), (2, -1), (2, 3)]:
            with self.assertRaises(ValueError):
                train2.batches([0], 1, batch, 1, [0]*30, n)
        self.assertEqual(len(train2.batches([0, 1], 2, 1, 1, n=3)[0]), 1)
        for n in range(3):
            items = train2.batches([0], 1, 2, 1, [0]*30, n)[0]
            self.assertEqual(len(items), 2)
            self.assertEqual(sum(x < 0 for x in items), n)

    def test_simple_loader_matches_full_bank(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp) / 's27'
            folder.mkdir()
            (folder / 'manifest.json').write_text('{"n": 1}')
            image = np.arange(192, dtype=np.uint8).reshape(8, 8, 3)
            self.assertTrue(cv2.imwrite(str(folder / '000000.png'), image))
            np.savez(folder / '000000.npz', **{key: image[:, :, 0] for key in train2.KEYS})
            full = train2.Bank(tmp, 27, 1)
            slim = train2.Bank(tmp, 27, 1, keys=simple.TRAINING_KEYS)
            for k in (0, -1, -2):
                expected = train2.Mixed(full, full)[k]
                actual = train2.Mixed(slim, slim)[k]
                self.assertEqual(len(actual), 5)
                torch.testing.assert_close(actual[0], expected[0])
                for i, key in enumerate(slim.keys):
                    torch.testing.assert_close(actual[i + 1], expected[full.keys.index(key) + 1])

    def test_simple_loss_empty_and_ignored_labels(self):
        for ignored in (0, 1):
            b = {key: torch.zeros(2, 16, 16, dtype=torch.uint8) for key in simple.TRAINING_KEYS}
            b['ignore'].fill_(ignored)
            b['deco_ignore'].fill_(ignored)
            logits = torch.zeros(2, 3, 16, 16, requires_grad=True)
            blocks = torch.zeros(2, 1, 4, 4, requires_grad=True)
            parts = simple.losses(None, logits, blocks, None, b)
            self.assertEqual(float(parts['text_hit']), 0)
            self.assertEqual(float(parts['line_hit']), 0)
            sum(parts.values()).backward()
            self.assertTrue(torch.isfinite(logits.grad).all())
            self.assertTrue(torch.isfinite(blocks.grad).all())

    def test_bank_shape_metadata(self):
        for shapes in ([], [False], [-1], [len(bank.E.SHAPES)], [0, 0], None):
            with self.subTest(shapes=shapes), self.assertRaisesRegex(ValueError, 'shape'):
                bank.manifest_shapes({'n': 1, 'shapes': shapes}, 's27', allow_legacy=True)
        self.assertIsNone(bank.manifest_shapes({'n': 1}, 'legacy', allow_legacy=True))
        with self.assertRaises(ValueError):
            bank.manifest_shapes({'n': 0, 'shapes': []}, 'empty')

    def test_resume_reproduces_weights_and_partial_log_window(self):
        # Run the production loop with CPU tensors and a tiny stochastic model.
        class Tiny(torch.nn.Module):
            def __init__(self):
                super().__init__()
                self.backbone = torch.nn.Conv2d(3, 1, 1)
                self.head = torch.nn.Conv2d(1, 1, 1)

            def forward(self, image, with_lines):
                x = self.head(self.backbone(image)) + torch.rand(())
                return x, x, x

        def objective(model, x, unit, lines, batch, weight):
            return {'cost': (x - batch['stroke']).square().mean()}

        class CpuTorch:
            def __getattr__(self, name):
                return getattr(torch, name)

            def device(self, name):
                return torch.device('cpu')

            def autocast(self, *args, **kwargs):
                return nullcontext()

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            folder = root / 's27'
            folder.mkdir()
            (folder / 'manifest.json').write_text('{"n": 3}')
            for i in range(3):
                image = np.full((8, 8, 3), i * 80, np.uint8)
                self.assertTrue(cv2.imwrite(str(folder / f'{i:06d}.png'), image))
                np.savez(folder / f'{i:06d}.npz', stroke=np.full((8, 8), i, np.uint8))

            def run(name, *extra):
                argv = ['train2.py', str(root / name), '--bank', tmp, '--steps', '8', '--batch', '2',
                        '--workers', '0', '--other-code', '--plain-grounds', *extra]
                with (patch.object(sys, 'argv', argv), patch.object(train2, 'torch', CpuTorch()),
                      patch.object(train2, 'cap_gpu'), patch.object(train2, 'CHECKPOINT', 4),
                      patch.object(torch.cuda, 'get_rng_state', return_value=torch.zeros(1, dtype=torch.uint8)),
                      patch.object(torch.cuda, 'set_rng_state'), patch.dict(os.environ, TEXT_MASK_SLOW='0')):
                    train2.main(keys=('stroke',), model_factory=Tiny, loss_fn=objective)
                state = torch.load(root / name / 'net.pt', weights_only=True)
                log = json.loads((root / name / 'log.json').read_text())
                return state['model'], [(line['step'], line['cost']) for line in log]

            full, continuous = run('full')
            resumed, split = run('split', '--resume', str(root / 'full' / 'ckpt-4.pt'))
            torch.testing.assert_close(full, resumed, rtol=0., atol=0.)
            self.assertEqual(continuous, split)

    def test_resume(self):
        args = dict(steps=100, batch=4, seed=27, data_seed=None, real_n=1, real_seed=27, bank_manifest={'n': 1},
                    real_manifest={'n': 10}, lr=.001, blr=.0003, blob_weight=.04, training_keys=('stroke',),
                    schedule={'warmup': 25}, training_code='abc')
        train2.validate_resume(args, args.copy(), 50)
        with self.assertRaisesRegex(SystemExit, 'data_seed'):
            train2.validate_resume({k: v for k, v in args.items() if k != 'data_seed'}, args, 50)
        for changed in [dict(training_code='changed'), dict(batch=5), dict(real_manifest={'n': 9}), dict(steps=120), dict(schedule={'warmup': 1})]:
            with self.assertRaises(SystemExit):
                train2.validate_resume(args, args | changed, 50)
        with tempfile.TemporaryDirectory() as tmp:
            target = Path(tmp) / 'ck.pt'
            train2.save_checkpoint({'step': 10}, target)
            with patch.object(torch, 'save', side_effect=OSError):
                with self.assertRaises(OSError):
                    train2.save_checkpoint({'step': 20}, target)
            self.assertEqual(torch.load(target, weights_only=True)['step'], 10)
