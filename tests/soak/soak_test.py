#!/usr/bin/env python3
"""The soak's verdict on growth (tests/soak/soak.py, growth_faults()): a
warm-up that levels off passes; memory, open files or threads that keep
rising, or switches that keep slowing, fail. Made-up runs, shaped as the
real ones (a warm-up from 250 to 520 MB over the first 60 switches, then a
plateau that wanders by +-10 MB), and two runs of the real player
(measured_runs.json): a clean one of 1,000 switches, and one with a leak
planted in it."""

import json
import math
import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import soak  # noqa: E402


def run(n=330, leak_kb=0, fd_every=0, thread_every=0, slow_ms=0.0, window_growth_kb=0):
    rows = []
    for i in range(1, n + 1):
        warm = 250 * 1024 + 270 * 1024 * (1 - math.exp(-i / 25))
        wander = 10 * 1024 * math.sin(i / 7)
        later = window_growth_kb if i > n * 0.6 else 0   # a bigger window, once: bigger buffers
        rows.append(dict(
            i=i, why="end" if i % 3 else "N", path="clip%d.mp4" % (i % 60),
            VmRSS=int(warm + wander + leak_kb * i + later),
            fds=24 + (i // fd_every if fd_every else 0) - (i % 5 == 0),
            Threads=17 + (i % 7) + (i // thread_every if thread_every else 0),
            switch_ms=int(80 + 30 * math.sin(i) + slow_ms * i),
        ))
    return rows


def measured(name):
    """A run of the real player (measured_runs.json), as rows."""
    with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "measured_runs.json")) as f:
        data = json.load(f)
    return [dict(zip(data["keys"], r)) for r in data["runs"][name]]


def kinds(rows):
    return sorted(f["kind"] + ":" + f["msg"].split()[0] for f in soak.growth_faults(rows))


class GrowthVerdict(unittest.TestCase):
    def test_a_plateau_passes(self):
        self.assertEqual(kinds(run()), [])

    def test_a_bigger_window_once_passes(self):
        # Fit to a bigger window part way: buffers grow once (90 MB, as a
        # real run stepped), then hold.
        self.assertEqual(kinds(run(window_growth_kb=90 * 1024)), [])

    def test_a_leak_of_3_mb_a_switch_fails(self):
        self.assertEqual(kinds(run(leak_kb=3 * 1024)), ["growth:memory"])
        self.assertEqual(kinds(run(n=120, leak_kb=3 * 1024)), ["growth:memory"])

    def test_open_files_that_keep_rising_fail(self):
        self.assertEqual(kinds(run(fd_every=20)), ["growth:open"])

    def test_threads_that_keep_rising_fail(self):
        self.assertEqual(kinds(run(thread_every=30)), ["growth:threads"])

    def test_switches_that_keep_slowing_fail(self):
        self.assertEqual(kinds(run(slow_ms=2.0)), ["slow:a"])

    def test_a_short_run_says_nothing(self):
        self.assertEqual(kinds(run(n=90, leak_kb=10 * 1024)), [])

    def test_the_real_players_climb_and_plateau_pass_at_every_length(self):
        # 1,000 switches of the real player: memory climbs in steps from
        # 250 to about 690 MB by switch 500, then holds. Cut anywhere from
        # 100 switches on, nothing is judged to grow.
        rows = measured("clean_1000")
        for n in range(100, len(rows) + 1, 10):
            self.assertEqual(kinds(rows[:n]), [], "cut at %d switches" % n)

    def test_the_real_player_with_a_planted_leak_fails(self):
        # The same player made to keep 3 MB of every file it opens.
        rows = measured("leak_3mb_a_file")
        for n in (100, 110, len(rows)):
            self.assertEqual(kinds(rows[:n]), ["growth:memory"], "cut at %d switches" % n)

    def test_slope(self):
        self.assertAlmostEqual(soak.slope([1, 2, 3, 4], [2, 4, 6, 8]), 2.0)
        self.assertEqual(soak.slope([1, 2], [5, 9]), 0.0)


if __name__ == "__main__":
    unittest.main()
