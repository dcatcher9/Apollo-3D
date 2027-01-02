import os
import sys
import unittest

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from sbs_relief import shade_relief, subpixel_disparity


class ReliefTests(unittest.TestCase):
    def setUp(self):
        self.w, self.h = 90, 60
        self.shape = dict(height=self.h, eye_width=self.w, content_scale_x=1., content_scale_y=1.)
        self.y, self.x = np.mgrid[:self.h, :self.w].astype(np.float32) + .5

    def field(self, eyes, *args, **kwargs):
        return subpixel_disparity(np.hstack(eyes), self.shape, self.w, self.h, *args, **kwargs)

    def eye(self, x, y):
        return np.stack((x / self.w, y / self.h), axis=-1)

    def test_tilted_surface_no_row_quantisation_or_common_shift(self):
        def eye(dy, slope):
            v = self.y * .84 + dy
            return self.eye(self.x - 1.3 - slope * v, v)
        eyes = [eye(3.6, .16), eye(5.1, -.05)]
        out = self.field(eyes) * (self.w / 100)
        region = np.s_[8:50, 15:80]
        np.testing.assert_allclose(out[region], .21 * self.y[region], atol=2e-5)
        np.testing.assert_allclose(self.field(eyes, crop=(15, 8, 80, 50)),
                                   self.field(eyes)[region], atol=1e-5)
        # Keep the derivative stencil inside the analytic region too.
        self.assertLess(np.ptp(shade_relief(out[region])[1:-1, 1:-1].astype(float)), 2)
        np.testing.assert_allclose(self.field(eyes[:1] * 2)[region], 0)

    def test_one_eye_gap_reversal_and_large_jump_have_no_surface(self):
        eye = self.eye(self.x, self.y)
        valid = np.ones((self.h, self.w * 2), dtype=bool)
        valid[10, self.w:] = False
        valid[:, 30] = False
        broken = eye.copy()
        broken[25:35, :, 1] -= 6 / self.h
        broken[:, 50:, 0] += 12 / self.w
        z = self.field([eye, broken], valid)
        self.assertTrue(np.isnan(z[10]).all() and np.isnan(z[:, 30]).all())
        self.assertTrue(np.isnan(z[20:24, 25]).all() and np.isnan(z[:, 52:61]).all())
        self.assertTrue(np.isfinite(z[11, 25]))
        self.assertTrue((shade_relief(z)[11, 25] == (22, 38, 52)).all())

    def test_adjacent_duplicate_positions_have_no_unique_inverse(self):
        eye = self.eye(self.x, self.y)
        broken = eye.copy()
        broken[:, 21, 0] = broken[:, 20, 0]
        broken[31, :, 1] = broken[30, :, 1]
        z = self.field([eye, broken])
        self.assertTrue(np.isnan(z[:, 20]).all())
        self.assertTrue(np.isnan(z[30]).all())
        self.assertTrue(np.isfinite(z[29, 19]))

    def test_duplicate_singletons_at_eye_edges_veto_both_inverse_passes(self):
        eye = self.eye(self.x, self.y)
        broken = eye.copy()
        broken[:, 0, 0] = broken[:, 1, 0]
        broken[-1, :, 1] = broken[-2, :, 1]
        z = self.field([eye, broken])
        self.assertTrue(np.isnan(z[:, 1]).all())
        self.assertTrue(np.isnan(z[-2]).all())
        np.testing.assert_allclose(z[:-2, 2:], 0)

    def test_duplicate_singletons_beside_coverage_holes_veto_both_inverse_passes(self):
        eye = self.eye(self.x, self.y)
        broken = eye.copy()
        broken[:, 21, 0] = broken[:, 20, 0]
        broken[31, :, 1] = broken[32, :, 1]
        valid = np.ones((self.h, self.w * 2), dtype=bool)
        valid[:, 22] = False
        valid[30, :self.w] = False
        z = self.field([broken, eye], valid)
        self.assertTrue(np.isnan(z[:, 20]).all())
        self.assertTrue(np.isnan(z[32]).all())
        self.assertTrue(np.isfinite(z[33, 19]))
        # Removing the competing samples restores the surviving run endpoints.
        valid[:, 21] = False
        valid[31, :self.w] = False
        self.assertTrue(np.isfinite(self.field([broken, eye], valid)[32, 20]))

    def test_isolated_samples_cannot_supply_an_inverse(self):
        eye = self.eye(self.x, self.y)
        valid = np.ones((self.h, self.w * 2), dtype=bool)
        valid[:, [19, 21]] = False
        valid[[29, 31], :self.w] = False
        z = self.field([eye, eye], valid)
        self.assertTrue(np.isnan(z[:, 20]).all())
        self.assertTrue(np.isnan(z[30]).all())
        self.assertTrue(np.isfinite(z[32, 22]))

    def test_letterbox_and_eye_width_units(self):
        self.shape.update(content_scale_y=.5, content_scale_x=.8)
        def eye(shift):
            return self.eye((self.x - 9 - shift) / .8, (self.y - 15) / .5)
        z = self.field([eye(2), eye(-1)])
        np.testing.assert_allclose(z[2:-2, 8:-8], 300 / self.w, atol=2e-5)
        self.assertTrue(np.isnan(z[0]).all())

    def test_round_surface_opposite_lights_and_shared_mask(self):
        z = 1 - ((self.x - 45) ** 2 + (self.y - 30) ** 2) / 500
        keep = np.ones(z.shape, bool)
        keep[10, 10] = False
        a = shade_relief(z, keep, light=(1, 0, 1))
        b = shade_relief(z, light=(-1, 0, 1))
        np.testing.assert_array_equal(a[20:40], b[20:40, ::-1])
        self.assertGreater(a[30, 20, 0], a[30, 70, 0])
        self.assertTrue((a[10, 9:12] == (22, 38, 52)).all())

    def test_bad_geometry(self):
        eye = self.eye(self.x, self.y)
        with self.assertRaises(ValueError):
            self.field([eye, eye], np.ones(self.x.shape))
        with self.assertRaises(ValueError):
            self.field([eye, eye], crop=(-1, 0, 50, 20))
        with self.assertRaises(ValueError):
            shade_relief(self.x, light=(0, 0, 0))
