"""Use synthetic images and indexes to exercise the review and export scripts."""
import io
import json
import os
from pathlib import Path
import runpy
import sys
import tempfile
import unittest
from unittest.mock import patch

from PIL import Image

import film_cuts
from mining import Pictures, checked_sheets, classifications, read_index


class Mining(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.src = self.root / 'images'
        self.src.mkdir()
        self.run_dir = self.root / 'animebg'
        self.run_dir.mkdir()
        self.spec = f'dir:{self.src}'

    def script(self, script, *args):
        with patch.object(sys, 'argv', [script, *map(str, args)]):
            runpy.run_path(str(Path(__file__).with_name(script)), run_name='__main__')

    def checks(self, *rows):
        path = self.root / 'check.jsonl'
        path.write_text(''.join(json.dumps(r) + '\n' for r in rows))
        return path

    def test_plate_counts_take_max_per_strip_and_short_preview_is_valid(self):
        import numpy as np
        import torch
        import paths
        import plate_text

        plates = self.root / 'plates'
        plates.mkdir()
        photo = plates / 'sample.jpg'
        Image.new('RGB', (1920, 1080)).save(photo)
        listing = self.root / 'test.json'
        listing.write_text('{"drop":["older.jpg"]}')
        cpu = torch.device('cpu')

        def predict(n):
            return np.full(n, 38, np.uint8), 0

        with patch.dict(os.environ, TEXT_MASK_WORK=str(self.root)), patch.object(paths, 'PLATES_WITH_TEXT', listing), \
                patch.object(plate_text, 'Mask') as model, patch.object(torch, 'device', return_value=cpu), \
                patch.object(plate_text, 'scoring_state', return_value={'model': {}}):
            net = model.return_value.to.return_value.eval.return_value
            net.predict.side_effect = [predict(n) for n in (10, 1, 2, 20, 30, 3)]
            self.assertEqual(plate_text.scan(['one', 'two']), {'sample.jpg': 60})
            net.predict.side_effect = [predict(51)] * 3
            self.script('plate_text2.py', 'new')
            self.assertEqual(json.loads(listing.read_bytes())['drop'], ['older.jpg', 'sample.jpg'])
            with Image.open(self.root / 'preview/plates_second.jpg') as preview:
                self.assertEqual(preview.size, (1920, 360))
            old = listing.read_bytes()
            with self.assertRaisesRegex(ValueError, 'no candidate'):
                self.script('plate_text2.py', 'new')
            self.assertEqual(listing.read_bytes(), old)

    def test_failed_review_write_preserves_old_file(self):
        from review_files import save_json
        f = self.root / 'index.json'
        f.write_text('[]')
        with self.assertRaises(TypeError):
            save_json(f, [object()])
        self.assertEqual(f.read_text(), '[]')
        self.assertEqual(list(self.root.glob('*.json')), [f])

    def test_mining_writes_partial_region_page_and_metadata(self):
        import numpy as np
        import torch

        Image.new('RGB', (96, 80), (0, 120, 240)).save(self.src / 'example.png')
        cpu = torch.device('cpu')
        mask = np.zeros((80, 96), np.uint8)
        mask[20:45, 20:60] = 255
        Image.new('RGB', (96, 80)).save(self.src / 'scattered.png')
        # Six islands, each below the 100-pixel crop limit but over 500 together.
        scattered = np.zeros_like(mask)
        for y in (10, 50):
            for x in (10, 40, 70):
                scattered[y:y + 9, x:x + 10] = 255
        with patch('model.Mask') as model, patch.object(torch, 'device', return_value=cpu), \
                patch.object(torch, 'load', return_value={'model': {}}):
            model.return_value.to.return_value.eval.return_value.predict.side_effect = [(mask,), (scattered,)]
            self.script('mine.py', 'example.pt', 45, self.run_dir, self.spec)
        result = json.loads((self.run_dir / 'regions.json').read_text())
        self.assertEqual(result['hit'], 2)
        self.assertEqual(result['unboxed'], [dict(picture='scattered.png', px=540)])
        self.assertEqual(len(result['regions']), 1)
        self.assertEqual(result['regions'][0]['px'], 1000)
        self.assertEqual(result['regions'][0]['picture'], 'example.png')
        with Image.open(self.run_dir / 'sheet_000.jpg') as page:
            self.assertEqual(page.size, (1840, 222))

    def test_repository_reviews_match_across_both_passes(self):
        root = Path(__file__).with_name('data') / 'eye_checks'
        for sheets, sorts, n in [('a[1-5]', 'sort[1-3]', 3355), ('steamboat', 'sort_steamboat', 54)]:
            checked, ids = checked_sheets(root.glob(sheets + '.jsonl'), n)
            self.assertEqual(len(checked), (n + 11) // 12)
            reviewed = classifications(root.glob(sorts + '.jsonl'), n, {'scene', 'none', 'overlay', 'both', 'unclear'})
            self.assertEqual(set(reviewed), ids)
        pd = classifications(root.glob('pd*.jsonl'), 1234, {'clean', 'scene', 'overlay', 'both', 'unclear'})
        self.assertEqual(len(pd), 1234)

    def test_sheet_export_and_second_pass_keep_original_ids(self):
        regions = []
        for i in range(13):
            name = f'{i:02d}.png'
            Image.new('RGB', (96, 80), (i, 32, 222)).save(self.src / name)
            regions.append(dict(picture=name, px=200, box=[4, 8, 90, 63], size=[96, 80]))
        (self.run_dir / 'regions.json').write_text(json.dumps({'regions': regions[::-1]}))
        review = self.checks(dict(sheet='p000', text=[3, 6]))
        with patch.dict(os.environ, MINE_ONLY=''):
            self.script('mine_pictures.py', self.run_dir, self.spec)
        with Image.open(self.run_dir / 'pictures/p001.jpg') as im:
            self.assertEqual(im.size, (2080, 680))
        self.assertEqual(read_index(self.run_dir)[6]['picture'], '06.png')
        with patch.dict(os.environ, MINE_ONLY=str(review)):
            self.script('mine_pictures.py', self.run_dir, self.spec)
        dst = self.root / 'export'
        self.script('mine_export.py', self.run_dir, self.spec, dst, review)
        self.assertEqual([r['n'] for r in json.loads((dst / 'kept.json').read_text())],
                         [0, 1, 2, 4, 5, 7, 8, 9, 10, 11])
        self.assertEqual(len(list(dst.glob('*.jpg'))), 10)
        review = self.checks(dict(n=3, kind='scene'), dict(n=6, kind='overlay', tilted=False))
        target = self.root / 'sorted'
        self.script('mine_sort_export.py', self.run_dir, self.spec, target, 1, review)
        self.assertTrue((target / 'test-scene/animebg-00003.jpg').exists())
        self.assertTrue((target / 'test-overlay/animebg-00006.jpg').exists())
        # A changed assignment cannot leave the same picture in both train and test.
        with self.assertRaisesRegex(ValueError, 'fresh folder'):
            self.script('mine_sort_export.py', self.run_dir, self.spec, target, 0, review)
        self.assertFalse((target / 'train/animebg-00003.jpg').exists())
        regions[0]['px'] += 1
        (self.run_dir / 'regions.json').write_text(json.dumps({'regions': regions}))
        with patch.dict(os.environ, MINE_ONLY=str(review)), self.assertRaisesRegex(ValueError, 'regions changed'):
            self.script('mine_pictures.py', self.run_dir, self.spec)

    def test_sheet_and_classification_errors_fail_before_export(self):
        for invalid in [dict(sheet='p001', text=[0]), dict(sheet='p000', text=[-1]),
                        dict(sheet='p001', text=[13]), dict(sheet='p002', text=[])]:
            with self.assertRaises(ValueError):
                checked_sheets([self.checks(invalid)], 13)
        for invalid in [dict(n=0, kind='typo'), dict(n=1, kind='scene'),
                        dict(n=0, kind='scene', tilted='false'), dict(n=False, kind='scene')]:
            with self.assertRaises(ValueError):
                classifications([self.checks(invalid)], 1, {'scene'})
        a = dict(n=0, kind='scene')
        with self.assertRaisesRegex(ValueError, 'duplicate'):
            classifications([self.checks(a, a)], 1, {'scene'})

    def test_indexed_tar_and_windows_names(self):
        pic = Image.new('RGB', (10, 10), (77, 22, 9))
        data = io.BytesIO()
        pic.save(data, 'PNG')
        (self.src / 'bg-01.tar').write_bytes(b'prefix' + data.getvalue() + b'suffix')
        index = {'files': {'x.png': dict(offset=6, size=len(data.getvalue()))}}
        (self.src / 'bg-01.json').write_text(json.dumps(index))
        source = Pictures(f'animebg:{self.src}')
        self.assertEqual(list(source.names()), ['bg-01.tar/x.png'])
        self.assertEqual(source.load('bg-01.tar/x.png').tobytes(), pic.tobytes())
        (self.src / 'dir').mkdir()
        pic.save(self.src / 'dir/x.png')
        self.assertEqual(Pictures(self.spec).load(r'dir\x.png').tobytes(), pic.tobytes())

    def test_build_pools_excludes_test_films_and_normalizes_review_paths(self):
        drawn = self.root / 'plates-drawn'
        drawn.mkdir()
        for key in ('pc3', 'pc6', 'elnino', 'whiteboard', 'morevna3'):
            (drawn / f'drawn_{key}_0008.jpg').touch()
        (drawn / 'drawn3s_pc3_0011.jpg').touch()
        (self.src / 'art').mkdir()
        (self.src / 'art/scene.jpg').touch()
        (self.src / 'art/unreviewed.jpg').touch()
        pd = self.root / 'pd12m'
        pd.mkdir()
        (pd / 'pictures.json').write_text(json.dumps([dict(n=0, picture=r'art\scene.jpg'),
                                                      dict(n=1, picture='art/unreviewed.jpg')]))
        env = {'TEXT_MASK_' + key: str(self.root) for key in ['BLENDER', 'WORK', 'MINE', 'PD12M']}
        (self.root / 'mined').mkdir()
        (self.root / 'sorted').mkdir()
        env.update(TEXT_MASK_MINED=str(self.root / 'mined'), TEXT_MASK_SORTED=str(self.root / 'sorted'))
        review = self.checks(dict(n=0, kind='scene'), dict(n=1, kind='both'))
        with patch.dict(os.environ, env):
            self.script('build_pools.py', self.root, review)
            pools = json.loads((self.root / 'pools.json').read_text())
            self.assertEqual(pools['2d'], [str(drawn / 'drawn_morevna3_0008.jpg')])
            self.assertEqual(pools['dense'], [str(self.src / 'art/scene.jpg')])
            self.assertEqual(json.loads((self.root / 'pools_clean.json').read_text())['dense'], [])
            for folder in ['mined/animebg', 'sorted/animebg/test-scene']:
                (self.root / folder).mkdir(parents=True)
                (self.root / folder / 'animebg-00001.jpg').touch()
            with self.assertRaisesRegex(ValueError, 'multiple export'):
                self.script('build_pools.py', self.root, review)

    def test_cuts_reject_collisions_and_invalid_intervals(self):
        for name in ('a.webm', 'b.ogv'):
            (self.src / name).touch()
        for seconds in (0, -1):
            with self.assertRaisesRegex(ValueError, 'positive'):
                film_cuts.cut(self.src, self.run_dir, lambda _: 'test', seconds)
        with self.assertRaisesRegex(ValueError, 'duplicate'):
            film_cuts.cut(self.src, self.run_dir, lambda _: 'test', 3)

    def test_missing_frame_and_corrupt_cache_cannot_enter_index(self):
        (self.src / 'a.webm').touch()
        with patch.object(film_cuts.paths, 'ffmpeg', return_value=('ffmpeg', 'ffprobe')), \
                patch.object(film_cuts.subprocess, 'run') as run:
            run.return_value.stdout = b'{"format":{"duration":"24.2"}}'
            with self.assertRaisesRegex(OSError, 'no frame'):
                film_cuts.cut(self.src, self.run_dir, lambda _: 'movie', 3)
            (self.run_dir / 'movie_0008.png').write_bytes(b'partial')
            with self.assertRaises(OSError):
                film_cuts.cut(self.src, self.run_dir, lambda _: 'movie', 3)

    def test_holdout_excludes_exact_training_seconds(self):
        with patch.object(film_cuts, 'cut', return_value=['elnino_0128.png', 'elnino_0131.png']), \
                patch.object(film_cuts, 'review_sheets'):
            (self.run_dir / 'frames').mkdir()
            self.script('film_test_cut.py', self.src, self.run_dir)
        self.assertEqual(json.loads((self.run_dir / 'keep.json').read_text()), ['elnino_0131.png'])
