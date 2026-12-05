"""label_gate.py: its checks run on a few items and every gated invariant holds there."""
import unittest

import label_gate


class LabelGate(unittest.TestCase):
    def test_invariants_hold_on_a_few_items(self):
        rows = label_gate.check((27, [0, 1, 2, 3]))
        self.assertEqual(len(rows), 4)
        for r in rows:
            for g in label_gate.GATED:
                self.assertEqual(r[g], 0, (g, r))


if __name__ == '__main__':
    unittest.main()
