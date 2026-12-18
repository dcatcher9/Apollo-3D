"""The exit code of run_eval is the verdict, also for a comparison bound to a control."""
import json
import os
import re
import tempfile
import unittest

import run_eval

HERE = os.path.dirname(os.path.abspath(__file__))


class RunEvalExitCodeTest(unittest.TestCase):
    def test_a_run_without_a_control_keeps_the_documented_codes(self):
        self.assertEqual(run_eval.process_exit_code([], [], []), 0)
        self.assertEqual(run_eval.process_exit_code([{"clip": "a"}], [], []), 1)
        self.assertEqual(run_eval.process_exit_code([], [{"clip": "a"}], []), 1)
        self.assertEqual(run_eval.process_exit_code([], [], [{"clip": "a"}]), 2)
        self.assertEqual(run_eval.process_exit_code([], [{"clip": "a"}], [{"clip": "a"}]), 1)

    def test_a_rejected_comparison_is_not_a_pass(self):
        self.assertEqual(run_eval.process_exit_code([], [], [], "screen_candidate"), 0)
        self.assertEqual(run_eval.process_exit_code([], [], [], "screen_neutral"), 0)
        for verdict in ("reject_primary", "reject_hard", "tradeoff"):
            self.assertEqual(run_eval.process_exit_code([], [], [], verdict), 1, verdict)
        for verdict in ("reject_evidence", "reject_run_gate", "a verdict added later"):
            self.assertEqual(run_eval.process_exit_code([], [], [], verdict), 2, verdict)

    def test_the_run_itself_still_decides_first(self):
        self.assertEqual(run_eval.process_exit_code([], [], [{"clip": "a"}], "screen_candidate"), 2)
        self.assertEqual(run_eval.process_exit_code([], [{"clip": "a"}], [], "reject_evidence"), 1)

    def test_every_verdict_the_decision_can_take_has_a_code(self):
        source = ""
        for name in ("sbsbench.py", "sbsbench_decision.py"):
            with open(os.path.join(HERE, name), encoding="utf-8") as f:
                source += f.read()
        produced = set(re.findall(r'verdict"?\]? = "([a-z_]+)"', source))
        self.assertIn("reject_primary", produced)
        self.assertIn("reject_run_gate", produced)
        self.assertEqual(produced - set(run_eval.AB_VERDICT_EXIT_CODES), set())

    def test_the_verdict_is_read_beside_the_report(self):
        with tempfile.TemporaryDirectory() as folder:
            report = os.path.join(folder, "report.html")
            with open(os.path.join(folder, "decision.json"), "w", encoding="utf-8") as f:
                json.dump({"verdict": "reject_primary"}, f)
            self.assertEqual(run_eval.read_ab_verdict(report), "reject_primary")
            with open(os.path.join(folder, "decision.json"), "w", encoding="utf-8") as f:
                json.dump({"verdict": None}, f)
            with self.assertRaises(ValueError):
                run_eval.read_ab_verdict(report)
            os.remove(os.path.join(folder, "decision.json"))
            with self.assertRaises(OSError):
                run_eval.read_ab_verdict(report)


if __name__ == "__main__":
    unittest.main()
