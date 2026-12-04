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


class SameSetup(unittest.TestCase):
    r = dict(args={'--seed': 27}, code='c', data={'env': {}}, tier='t')

    def test_same(self):
        self.assertEqual(X.same_setup(self.r, {'--seed': 27}, 'c', {'env': {}}, 't'), '')

    def test_each_difference(self):
        self.assertEqual(X.same_setup(self.r, {'--seed': 28}, 'c', {'env': {}}, 't'), 'other arguments')
        self.assertEqual(X.same_setup(self.r, {'--seed': 27}, 'd', {'env': {}}, 't'), 'other code')
        self.assertEqual(X.same_setup(self.r, {'--seed': 27}, 'c', {'env': {'A': '1'}}, 't'), 'other data')
        self.assertEqual(X.same_setup(self.r, {'--seed': 27}, 'c', {'env': {}}, 'u'), 'other tier')
        self.assertEqual(X.same_setup({}, {'--seed': 27}, 'c', {'env': {}}, 't'), 'other arguments')

    def test_code_hash_is_stable(self):
        _, a = X.git_state()
        self.assertEqual(len(a), 16)
        self.assertEqual(a, X.git_state()[1])


if __name__ == '__main__':
    unittest.main()
