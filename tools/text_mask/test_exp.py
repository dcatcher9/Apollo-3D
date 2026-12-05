"""exp.py's decision rule (paired, either direction, the one-seed margin), its metric steps and its run reuse."""
import unittest

import exp as X


class Verdict(unittest.TestCase):
    def test_better_needs_every_pair(self):
        self.assertEqual(X.verdict([(85, 80), (84, 80)], True, 1., 2.), 'better')
        self.assertEqual(X.verdict([(85, 80), (81, 80)], True, 1., 2.), 'same')

    def test_lower_is_better(self):
        self.assertEqual(X.verdict([(60, 70), (65, 72)], False, 1., 3.), 'better')
        self.assertEqual(X.verdict([(75, 70), (80, 72)], False, 1., 3.), 'worse')

    def test_step_floors_the_band(self):
        self.assertEqual(X.verdict([(83, 80), (83, 80)], True, 4., 1.), 'same')

    def test_step_only_and_one_seed(self):
        self.assertEqual(X.verdict([(83, 80), (83, 80)], True, 1., None), 'better (step only)')
        self.assertEqual(X.verdict([(83, 80)], True, 1., 2.), 'same (one seed)')
        self.assertEqual(X.verdict([(85, 80)], True, 1., 2.), 'better (one seed)')


class Resolution(unittest.TestCase):
    s = dict(free_pictures={'films': 50, '3d': 25}, synth_pictures=300, elements=496, units=462)

    def test_steps(self):
        self.assertAlmostEqual(X.resolution(self.s, 'blob 3d'), 4.)
        self.assertAlmostEqual(X.resolution(self.s, 'blob_share_all'), 100 / 75)
        self.assertAlmostEqual(X.resolution(self.s, 'synth_blob_share'), 100 / 300)
        self.assertAlmostEqual(X.resolution(self.s, 'element_recall'), 100 / 496)
        self.assertAlmostEqual(X.resolution(self.s, 'unit_recall'), 100 / 462)

    def test_unknown_group(self):
        self.assertEqual(X.resolution(self.s, 'blob drawn'), 0.)


class Stability(unittest.TestCase):
    def seeds(self, **kw):
        base = dict(free_pictures={'films': 34, 'films all': 261}, synth_pictures=300, elements=448, units=430,
                    blob_share={'films': 10., 'films all': 12.}, element_recall=94., merge_rate=10.,
                    merge_harmful_rate=.5, split_rate=.2, element_coverage=97.)
        other = dict(base, **kw)
        return [base, other]

    def test_met_with_harmless_merges_and_a_small_group_apart(self):
        # the merge rate and the coverage are shown only; a 34-picture group (step 2.94) cannot show a 2-point gap
        ss = self.seeds(merge_rate=16., element_coverage=90., blob_share={'films': 20., 'films all': 13.})
        out, met = X.stability(ss, X.METRICS | {'blob films': False, 'blob films all': False})
        self.assertNotIn('merge_rate', out)
        self.assertNotIn('element_coverage', out)
        self.assertEqual(out['blob films'][3], 'too small')
        self.assertEqual(out['blob films all'][3], 'ok')
        self.assertTrue(met)

    def test_harmful_merges_and_recall_decide(self):
        out, met = X.stability(self.seeds(merge_harmful_rate=2., element_recall=92.), X.METRICS)
        self.assertEqual((out['merge_harmful_rate'][3], out['element_recall'][3]), ('FAIL', 'FAIL'))
        self.assertFalse(met)


class SameSetup(unittest.TestCase):
    r = dict(config={'trainer': 'train2.py'}, args={'--seed': 27}, code='c', data={'env': {}}, tier='t')

    def test_same(self):
        self.assertEqual(X.same_setup(self.r, 'train2.py', {'--seed': 27}, 'c', {'env': {}}, 't'), '')

    def test_each_difference(self):
        def why(*a):
            return X.same_setup(self.r, *a)
        self.assertEqual(why('backbone_check.py', {'--seed': 27}, 'c', {'env': {}}, 't'), 'other trainer')
        self.assertEqual(why('train2.py', {'--seed': 28}, 'c', {'env': {}}, 't'), 'other arguments')
        self.assertEqual(why('train2.py', {'--seed': 27}, 'd', {'env': {}}, 't'), 'other code')
        self.assertEqual(why('train2.py', {'--seed': 27}, 'c', {'env': {'A': '1'}}, 't'), 'other data')
        self.assertEqual(why('train2.py', {'--seed': 27}, 'c', {'env': {}}, 'u'), 'other tier')

    def test_spelled_default_data_seed_is_the_same(self):
        r = dict(self.r, args={'--seed': 27, '--data-seed': 27})
        self.assertEqual(X.same_setup(r, 'train2.py', {'--seed': 27}, 'c', {'env': {}}, 't'), '')
        r = dict(self.r, args={'--seed': 27, '--data-seed': 28})
        self.assertEqual(X.same_setup(r, 'train2.py', {'--seed': 27}, 'c', {'env': {}}, 't'), 'other arguments')

    def test_code_hash_is_stable(self):
        cfg = {'trainer': 'train2.py'}
        _, a = X.git_state(cfg)
        self.assertEqual(len(a), 16)
        self.assertEqual(a, X.git_state(cfg)[1])

    def test_code_files_follow_imports(self):
        import paths
        files = paths.code_files('train2.py', 'evaluate2.py')
        for f in ('train2.py', 'evaluate2.py', 'bank.py', 'synth2.py', 'elements.py', 'model2.py', 'paths.py'):
            self.assertIn(f, files)
        self.assertNotIn('exp.py', files)
        self.assertFalse([f for f in files if f.startswith('test_')])


if __name__ == '__main__':
    unittest.main()
