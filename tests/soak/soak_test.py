#!/usr/bin/env python3
"""The soak's verdict on growth (tests/soak/soak.py, growth_faults() and
not_judged()): a warm-up that levels off passes; memory, open files or
threads that keep rising, or switches that keep slowing, fail; a run too
short to judge memory says so. Made-up runs, shaped as the real ones (a
warm-up from 250 to 520 MB over the first 60 switches, then a plateau that
wanders by +-10 MB), and runs of the real player (measured_runs.json):
clean ones, and ones with a leak planted in the player."""

import json
import math
import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import soak  # noqa: E402


def run(n=330, leak_kb=0, fd_every=0, thread_every=0, slow_ms=0.0, window_growth_kb=0,
        files=60, slow_keys_ms=0.0, keys_in_3=1, handles=False, handle_every=0, handle_step=0):
    rows = []
    for i in range(1, n + 1):
        warm = 250 * 1024 + 270 * 1024 * (1 - math.exp(-i / 25))
        wander = 10 * 1024 * math.sin(i / 7)
        later = window_growth_kb if i > n * 0.6 else 0   # a bigger window, once: bigger buffers
        why = "N" if i % 3 < keys_in_3 else "end"
        rows.append(dict(
            i=i, why=why, path="clip%d.mp4" % (i % files),
            VmRSS=int(warm + wander + leak_kb * i + later),
            fds=24 + (i // fd_every if fd_every else 0) - (i % 5 == 0),
            Threads=17 + (i % 7) + (i // thread_every if thread_every else 0),
            switch_ms=int(80 + 30 * math.sin(i) + slow_ms * i + (slow_keys_ms * i if why == "N" else 0)),
        ))
        if handles:
            # Windows handles under Wine: a warm-up from 400 to 700 over the
            # first 60 switches, then they wander with what plays (a
            # decoder's threads and events), here by up to 60.
            rows[-1]["handles"] = int(400 + 300 * (1 - math.exp(-i / 25)) + 60 * abs(math.sin(i * 1.7)) + (i // handle_every if handle_every else 0)
                                      + (handle_step if i > n * 0.7 else 0))
    return rows


def measured(name):
    """A run of the real player (measured_runs.json), as rows."""
    with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "measured_runs.json")) as f:
        data = json.load(f)
    return [dict(zip(data["keys"], r)) for r in data["runs"][name]]


CLEAN = ("clean_1000", "clean_330", "clean_301", "clean_151")
WINE_CLEAN = ("wine_clean_330", "wine_clean_1000")


def kinds(rows):
    return sorted(f["kind"] + ":" + f["msg"].split()[0] for f in soak.growth_faults(rows))


def wine_kinds(rows):
    return sorted(f["kind"] + ":" + f["msg"].split()[0] for f in soak.growth_faults(rows, open_files=False))


def plus(rows, mb_a_switch=0.0, step_mb=0, step_at=1.0):
    """rows with a leak, or one step up at a share of the run, added."""
    return [dict(r, VmRSS=int(r["VmRSS"] + 1024 * (mb_a_switch * k + (step_mb if k >= step_at * len(rows) else 0))))
            for k, r in enumerate(rows)]


class GrowthVerdict(unittest.TestCase):
    def test_a_plateau_passes(self):
        self.assertEqual(kinds(run()), [])

    def test_a_bigger_window_once_passes(self):
        # Fit to a bigger window part way: buffers grow once (90 MB, as a
        # real run stepped), then hold.
        self.assertEqual(kinds(run(window_growth_kb=90 * 1024)), [])

    def test_a_leak_of_3_mb_a_switch_fails(self):
        self.assertEqual(kinds(run(leak_kb=3 * 1024)), ["growth:memory"])

    def test_a_short_run_leaves_memory_unjudged_and_says_so(self):
        rows = run(n=299, leak_kb=3 * 1024)
        self.assertEqual(kinds(rows), [])
        self.assertTrue(any(s.startswith("memory not judged") for s in soak.not_judged(rows)))
        self.assertEqual(soak.not_judged(run(n=300)), [])

    def test_open_files_that_keep_rising_fail(self):
        self.assertEqual(kinds(run(fd_every=20)), ["growth:open"])

    def test_threads_that_keep_rising_fail(self):
        self.assertEqual(kinds(run(thread_every=30)), ["growth:threads"])

    def test_handles_that_wander_pass(self):
        self.assertEqual(kinds(run(handles=True)), [])

    def test_handles_kept_from_every_second_file_fail(self):
        self.assertEqual(kinds(run(handles=True, handle_every=2)), ["growth:handles"])
        self.assertEqual(kinds(run(n=120, handles=True, handle_every=3)), ["growth:handles"])

    def test_handles_kept_from_one_file_in_ten_pass(self):
        # Under LEAK_HANDLES_A_SWITCH: the rule's limit, said in README.md.
        self.assertEqual(kinds(run(handles=True, handle_every=10)), [])

    def test_one_step_up_in_handles_passes(self):
        self.assertEqual(kinds(run(handles=True, handle_step=200)), [])

    def test_handles_in_a_short_run_say_nothing(self):
        self.assertEqual(kinds(run(n=90, handles=True, handle_every=1)), [])

    def test_under_wine_open_files_are_left_to_the_handles(self):
        # Wine's descriptors follow its threads: a run with a decoder's
        # threads up late reads as open files rising, which they aren't.
        rows = run(fd_every=20, handles=True)
        self.assertEqual(kinds(rows), ["growth:open"])
        self.assertEqual(sorted(f["kind"] + ":" + f["msg"].split()[0]
                                for f in soak.growth_faults(rows, open_files=False)), [])
        rows = run(fd_every=20, handles=True, handle_every=2)
        self.assertEqual(sorted(f["kind"] + ":" + f["msg"].split()[0]
                                for f in soak.growth_faults(rows, open_files=False)), ["growth:handles"])

    def test_the_windows_builds_clean_runs_under_wine_pass_at_every_length(self):
        # The Windows build under Wine, 330 and 1,000 switches: handles
        # wander between about 137 and 158, memory levels off. Judged as
        # under Wine (open files left to the handles), nothing grows.
        for name in WINE_CLEAN:
            rows = measured(name)
            for n in range(100, len(rows) + 1, 7):
                self.assertEqual(wine_kinds(rows[:n]), [], "%s cut at %d switches" % (name, n))

    def test_a_handle_kept_from_every_other_file_under_wine_fails(self):
        for name in WINE_CLEAN:
            rows = [dict(r, handles=r["handles"] + k // 2) for k, r in enumerate(measured(name))]
            for n in (100, 300, len(rows)):
                self.assertEqual(wine_kinds(rows[:n]), ["growth:handles"], "%s cut at %d" % (name, n))

    def test_the_wine_processs_descriptors_follow_its_threads(self):
        # Why open files aren't judged under Wine: 4 for each thread, and
        # about 20 more, in nearly every row.
        for name in WINE_CLEAN:
            rows = measured(name)
            near = [r for r in rows if abs(r["fds"] - 4 * r["Threads"] - 20) <= 1]
            self.assertGreater(len(near), 0.95 * len(rows), name)

    def test_handles_that_couldnt_be_read_are_said_unjudged(self):
        rows = measured("wine_clean_330")
        self.assertEqual(soak.handles_not_judged(rows), [])
        gone = [dict(r, handles=None) if k % 3 else r for k, r in enumerate(rows)]
        self.assertTrue(soak.handles_not_judged(gone)[0].startswith("handles not judged"))
        self.assertEqual(soak.handles_not_judged(gone[:90]), [])   # too short for either anyway
        # A probe that answers 0 read nothing: a live process holds handles.
        zero = [dict(r, handles=0) for r in rows]
        self.assertTrue(soak.handles_not_judged(zero)[0].startswith("handles not judged"))
        # Handles read in too few switches aren't judged for growth either,
        # however they climb: the summary says "not judged", not both.
        climbing = [dict(r, handles=150 + k) if r.get("handles") else r for k, r in enumerate(gone)]
        self.assertFalse([f for f in soak.growth_faults(climbing, open_files=False)
                          if f["msg"].startswith("handles")])

    def test_ns_own_file_change_is_timed_from_the_key(self):
        # On Linux N's own change follows the key by about 40 ms: it ends
        # the file with reason "stop", and is N's switch, not a move-on.
        key = 100.0
        ev = [(key + 0.040, {"event": "end-file", "reason": "stop"}),
              (key + 0.042, {"event": "start-file"}),
              (key + 0.120, {"event": "playback-restart"})]
        self.assertIsNone(soak.moved_on_before_key(ev, key))
        self.assertIsNone(soak.moved_on_before_key([], key))

    def test_n_pressed_as_the_list_moved_on_is_timed_from_the_files_end(self):
        key = 100.0
        # The file ended before the key and the next one wasn't playing yet
        # (under Wine a file opens in 0.2-0.5 s): the press is that move.
        ev = [(key - 0.30, {"event": "end-file", "reason": "eof"}),
              (key - 0.29, {"event": "start-file"}),
              (key + 0.20, {"event": "playback-restart"})]
        self.assertEqual(soak.moved_on_before_key(ev, key), key - 0.30)
        # An end that reached the soak just after the key still counts.
        ev = [(key + 0.02, {"event": "end-file", "reason": "eof"})]
        self.assertEqual(soak.moved_on_before_key(ev, key), key + 0.02)
        # A file that couldn't play ends with "error": the list moves on too.
        ev = [(key - 0.1, {"event": "end-file", "reason": "error"})]
        self.assertEqual(soak.moved_on_before_key(ev, key), key - 0.1)

    def test_the_newest_of_two_ends_before_n_counts(self):
        # Two files ended since the last one the soak saw begin to play (it
        # can be a file behind): the newest end is the one the person saw.
        key = 100.0
        # Two files ended since the last one began to play (the soak a file
        # behind): the newest end is the one the person saw.
        ev = [(key - 2.0, {"event": "end-file", "reason": "eof"}),
              (key - 1.8, {"event": "playback-restart"}),
              (key - 0.30, {"event": "end-file", "reason": "eof"}),
              (key - 0.29, {"event": "start-file"}),
              (key + 0.20, {"event": "playback-restart"})]
        self.assertEqual(soak.moved_on_before_key(ev, key), key - 0.30)

    def test_n_pressed_after_the_next_file_plays_is_its_own_switch(self):
        key = 100.0
        ev = [(key - 1.0, {"event": "end-file", "reason": "eof"}),
              (key - 0.9, {"event": "start-file"}),
              (key - 0.6, {"event": "playback-restart"}),
              (key + 0.04, {"event": "end-file", "reason": "stop"})]
        self.assertIsNone(soak.moved_on_before_key(ev, key))
        # An end long after the key isn't the file the person saw end.
        ev = [(key + 0.5, {"event": "end-file", "reason": "eof"})]
        self.assertIsNone(soak.moved_on_before_key(ev, key))

    def test_wine_paths(self):
        self.assertEqual(soak.win_path("/a/b c.mp4"), "Z:\\a\\b c.mp4")
        self.assertEqual(soak.linux_path("Z:\\a\\b c.mp4"), "/a/b c.mp4")
        self.assertEqual(soak.linux_path("z:/a/b.mp4"), "/a/b.mp4")
        self.assertEqual(soak.linux_path("/a/b.mp4"), "/a/b.mp4")
        self.assertEqual(soak.linux_path("C:\\x.mp4"), "C:\\x.mp4")

    def test_switches_that_keep_slowing_fail(self):
        self.assertEqual(kinds(run(slow_ms=2.0)), ["slow:a"])

    def test_slowing_seen_in_fewer_than_10_files_says_nothing(self):
        self.assertEqual(kinds(run(slow_ms=2.0, files=9)), [])

    def test_only_switches_after_a_files_end_count_for_speed(self):
        # N presses (two switches in three here) that slow down are not the
        # switch after a file's end that the rule compares.
        self.assertEqual(kinds(run(slow_keys_ms=4.0, keys_in_3=2)), [])

    def test_a_short_run_says_nothing(self):
        self.assertEqual(kinds(run(n=90, leak_kb=10 * 1024, fd_every=5, thread_every=5)), [])
        self.assertTrue(soak.not_judged(run(n=90))[0].startswith("nothing on growth"))

    def test_the_real_players_clean_runs_pass_at_every_length(self):
        # Clean runs of the real player, 151 to 1,000 switches: memory climbs
        # in steps (in one, 3.5 MB a switch over its first 90), then holds.
        # Cut anywhere from 100 switches on, nothing is judged to grow.
        for name in CLEAN:
            rows = measured(name)
            for n in range(100, len(rows) + 1):
                self.assertEqual(kinds(rows[:n]), [], "%s cut at %d switches" % (name, n))

    def test_a_clean_run_under_300_switches_leaves_memory_unjudged(self):
        self.assertTrue(soak.not_judged(measured("clean_151"))[0].startswith("memory not judged"))

    def test_the_real_player_with_a_1_mb_leak_fails_from_300_switches(self):
        # The player made to keep 1 MB of every file it opens: +700 MB in 331.
        rows = measured("leak_1mb_a_file")
        self.assertGreaterEqual(len(rows), 330)
        for n in range(soak.MEMORY_MIN_SWITCHES, len(rows) + 1):
            self.assertEqual(kinds(rows[:n]), ["growth:memory"], "cut at %d switches" % n)

    def test_the_real_player_with_a_3_mb_leak_fails_from_300_switches(self):
        rows = measured("leak_3mb_a_file")
        self.assertGreaterEqual(len(rows), 330)
        for n in range(soak.MEMORY_MIN_SWITCHES, len(rows) + 1):
            self.assertEqual(kinds(rows[:n]), ["growth:memory"], "cut at %d switches" % n)

    def test_a_3_mb_leak_in_a_short_run_is_left_unjudged_not_passed(self):
        rows = measured("leak_3mb_a_file_short")
        self.assertEqual(kinds(rows), [])
        self.assertTrue(soak.not_judged(rows)[0].startswith("memory not judged"))

    def test_leaks_of_a_mb_a_switch_and_more_added_to_a_clean_run_fail(self):
        clean = measured("clean_1000")
        for mb in (0.8, 1.0, 1.9):
            for n in (300, 500, 1000):
                self.assertEqual(kinds(plus(clean[:n], mb_a_switch=mb)), ["growth:memory"],
                                 "%.1f MB a switch, %d switches" % (mb, n))

    def test_one_step_up_late_in_a_clean_run_passes(self):
        # A Fit to a bigger window late on: memory steps up once and holds.
        clean = measured("clean_1000")
        for n in (300, 1000):
            for at in (0.55, 0.65, 0.8, 0.9):
                self.assertEqual(kinds(plus(clean[:n], step_mb=250, step_at=at)), [],
                                 "250 MB at %.2f of %d switches" % (at, n))

    def test_rise(self):
        self.assertAlmostEqual(soak.rise([1, 3, 5, 7]), 2.0)
        self.assertEqual(soak.rise([5, 5, 5, 105, 105, 105, 105, 105, 105, 105]), 0.0)

    def test_slope(self):
        self.assertAlmostEqual(soak.slope([1, 2, 3, 4], [2, 4, 6, 8]), 2.0)
        self.assertEqual(soak.slope([1, 2], [5, 9]), 0.0)


if __name__ == "__main__":
    unittest.main()
