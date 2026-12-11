"""tools/compare.py's command line. --cases N is a sample: the guard lets compare.py run outside tools/longrun.py only
with it (CLAUDE.md Workflow 2), so it must never add the random cases - 2026-11-25 `--cases 15` still ran 2000 random
cases on 15 settings, the max ones among them, for 78 minutes before it was stopped."""
import os
import sys
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import compare  # noqa: E402


class CompareArgsTest(unittest.TestCase):
    def test_cases_is_a_sample_with_no_random_cases(self):
        a = compare.parse_args(["--cases", "15"])
        self.assertEqual((a["cases"], a["count"]), (15, 0))

    def test_a_count_with_cases_stops_and_says_how(self):
        with self.assertRaises(SystemExit) as e:
            compare.parse_args(["2000", "--cases", "3"])
        self.assertIn("longrun.py", str(e.exception.code))

    def test_count_zero_with_cases_is_the_same_sample(self):
        a = compare.parse_args(["0", "--cases", "15", "--only", "9"])
        self.assertEqual((a["cases"], a["count"], a["only"]), (15, 0, 9))

    def test_no_arguments_run_everything(self):
        a = compare.parse_args([])
        self.assertEqual((a["cases"], a["count"], a["seed"]), (None, 2000, 1))

    def test_workers_take_the_hand_cases_with_the_count(self):
        # (main_jobs passes the parent's hand-written cases to each setting's process by --hand, the count beside it:
        # the command it builds, read back - findings #122: a --cases there would run each setting with no random cases)
        a = compare.parse_args(compare.worker_args(2000, 1, 3))
        self.assertEqual((a["cases"], a["count"], a["seed"], a["only"]), (len(compare.CASES), 2000, 1, 3))


class CompareTimeTest(unittest.TestCase):
    """#95: each setting's run prints its engines' time before the "same:" line, main_jobs reads it back and prints
    a table, the slowest first; the "same:" line stays the last."""

    def test_a_setting_line_reads_back(self):
        line = compare.time_line(5, 1234.56, 78.9)
        self.assertEqual(compare.read_time(["x", line, "same: 1 cases, 2 keys"]), (1234.6, 78.9))

    def test_no_time_line_is_none(self):
        self.assertIsNone(compare.read_time(["same: 1 cases, 2 keys, 1 settings, 0 photo frames"]))

    def test_the_table_puts_the_slowest_first(self):
        table = compare.time_table([(0, 10.0, (6.0, 3.0)), (1, 99.0, (90.0, 8.0)), (2, 50.0, None)],
                                   [{"a": 1}, {"b": 2}, {"c": 3}]).splitlines()
        self.assertEqual([int(r.split()[0]) for r in table[1:]], [1, 2, 0])
        self.assertIn("python     90.0 s", table[1])
        self.assertIn("?", table[2])


if __name__ == "__main__":
    unittest.main()
