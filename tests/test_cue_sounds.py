"""Lining a trace of the game's sounds up with a recording, on made-up audio."""
import os
import pathlib
import sys
import tempfile
import unittest

import numpy as np

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent.parent / "tools" / "analysis"))
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent.parent / "tools" / "analysis" / "clean"))

import cue_sounds as cs  # noqa: E402
import leftovers  # noqa: E402

R = cs.R
TEXT = (0.029, [(1375.0, 0.0), (1500.0, -8.0), (3875.0, -15.0)], 0.029)
BLIP = (0.090, [(2000.0, 0.0), (6000.0, -13.0), (9875.0, -18.0)], 0.018)


def hiss(seconds, seed=1):
    return 0.002 * np.random.default_rng(seed).standard_normal((int(seconds * R), 2))


def burst(x, at, pitches, seconds, level=0.1):
    n = int(seconds * R)
    t = np.arange(n) / R
    ramp = np.minimum(1.0, np.minimum(np.arange(n), n - 1 - np.arange(n)) / (0.002 * R))
    for hz in pitches:
        x[int(at * R):int(at * R) + n] += (level * ramp * np.sin(2 * np.pi * hz * t))[:, None]


def evidence_at(ev, at):
    return ev[int(round(cs.frame_at(at, cs.N, cs.HOP)))]


class Runs(unittest.TestCase):
    def test_a_pause_or_another_sound_starts_a_new_run(self):
        cues = [(1.00, "e38", 60), (1.05, "e38", 63), (1.10, "e38", 66), (1.50, "e38", 90), (1.55, "e32", 93)]
        self.assertEqual([(name, len(c)) for name, c in cs.runs_of(cues)], [("e38", 3), ("e38", 1), ("e32", 1)])

    def test_slots_are_the_games_frames_between_characters(self):
        self.assertEqual(cs.slots_of([(0, "e38", 100), (0, "e38", 103), (0, "e38", 109), (0, "e38", 112)]), (3, "11011"))
        self.assertEqual(cs.slots_of([(0, "e32", 8), (0, "e32", 12), (0, "e32", 20)]), (4, "1101"))
        self.assertEqual(cs.slots_of([(0, "e32", 8)]), (1, "1"))

    def test_only_the_text_sounds_are_text(self):
        self.assertTrue(cs.is_text("e38"))
        self.assertFalse(cs.is_text("e03"))
        self.assertFalse(cs.is_text("m06"))


class Evidence(unittest.TestCase):
    def test_a_hit_shows_at_its_middle_and_not_between_hits(self):
        x = hiss(2.0)
        burst(x, 1.0, [1406.0, 3844.0], 0.029)
        ev = cs.short_evidence(cs.levels(x, cs.N, cs.HOP), TEXT[0], TEXT[1], core=TEXT[2])
        self.assertGreater(evidence_at(ev, 1.0145), 10)
        self.assertLess(evidence_at(ev, 1.04), 2)
        self.assertLess(evidence_at(ev, 0.5), 2)

    def test_a_click_passes_for_a_blip_unless_its_pitches_must_be_narrow(self):
        x = hiss(2.0)
        x[int(1.0 * R):int(1.0 * R) + 96] += 0.3   # a click: every pitch at once
        L = cs.levels(x, cs.N, cs.HOP)
        wide = cs.short_evidence(L, BLIP[0], BLIP[1], core=BLIP[2])
        narrow = cs.short_evidence(L, BLIP[0], BLIP[1], narrow=True, core=BLIP[2])
        at = slice(int(cs.frame_at(0.99, cs.N, cs.HOP)), int(cs.frame_at(1.02, cs.N, cs.HOP)))
        self.assertGreater(wide[at].max(), 8)
        self.assertLess(narrow[at].max(), 4)

    def test_in_pieces_is_the_same_as_at_once(self):
        x = hiss(50.0)
        for at in (0.5, 19.99, 20.01, 39.5, 49.5):
            burst(x, at, [1406.0, 3844.0], 0.029)
        whole = cs.short_evidence(cs.levels(x, cs.N, cs.HOP), TEXT[0], TEXT[1], core=TEXT[2])
        pieces = cs.evidence_of(x, {"e37": TEXT})["e37"]
        self.assertEqual(len(pieces), len(whole))
        np.testing.assert_allclose(pieces[10:-10], whole[10:-10], atol=1e-6)

    def test_a_tracked_sound_shows_where_it_starts(self):
        x = hiss(4.0)
        tracks = [(0.0, 0.15, 1984.0, 0.0), (0.19, 0.35, 1984.0, -1.0), (0.0, 0.15, 5953.0, -11.0)]
        for t0, t1, hz, db in tracks:
            burst(x, 2.0 + t0, [hz], t1 - t0, level=0.05 * 10 ** (db / 20))
        starts = np.arange(1.0, 3.0, 0.004)
        ev = cs.tracked_evidence(cs.levels(x, cs.LONG_N, cs.LONG_HOP), tracks, starts)
        self.assertAlmostEqual(starts[int(ev.argmax())], 2.0, delta=0.03)
        self.assertGreater(ev.max(), cs.TRACKED_STANDS)
        self.assertGreater(ev.max() - np.median(ev), cs.TRACKED_OVER)


class Slide(unittest.TestCase):
    def test_each_run_is_found_where_the_recording_has_it(self):
        """Two runs 0.7 s late and, after a wait, one 0.2 s late: as the recorded game was."""
        x = hiss(12.0)
        period = 3 / 60.0988
        cues, late = [], {1.0: 0.7, 3.0: 0.7, 7.0: 0.2}
        for start, by in late.items():
            for i in range(12):
                if i == 5:
                    continue   # a pause in the text: what tells one slide from the next character's
                at = start + i * period
                cues.append((at, "e37", int(round(at * 60.0988))))
                burst(x, at + by - 0.0145, [1406.0, 3844.0], 0.029)
        D = cs.evidence_of(x, {"e37": TEXT})
        runs = [(name, c) for name, c in cs.runs_of(cues)]
        self.assertEqual(len(runs), 3)
        slides = cs.slide(runs, D, 0.0)
        for (name, c), (off, at_it, own_best) in zip(runs, slides):
            self.assertAlmostEqual(off, late[c[0][0]], delta=0.004)
            self.assertGreater(at_it, cs.RUN_SHOWS)


class WriteLines(unittest.TestCase):
    def test_the_lines_go_ahead_of_the_first_loop_and_replace_the_old_ones(self):
        before = os.getcwd()
        with tempfile.TemporaryDirectory() as tmp:
            os.chdir(tmp)
            try:
                path = pathlib.Path("data/cues/zen.toml")
                path.parent.mkdir(parents=True)
                path.write_text("rate = 1.0\nscripted = 1.0 9.0\nsounded = e32 7.000 # by hand: heard\nloop = 10.0 20.0 5.0\ntake = 1 2 3\n")
                cs.write_lines("zen", 0.0166833, [(2.0, "e38", 3, "1101")], [(1.5, "e10")])
                cs.write_lines("zen", 0.0166833, [(2.5, "e38", 3, "111")], [(1.5, "e10"), (3.0, "e03")])
                lines = path.read_text().splitlines()
            finally:
                os.chdir(before)
        self.assertEqual(lines[:2], ["rate = 1.0", "scripted = 1.0 9.0"])
        self.assertEqual(lines[-2:], ["loop = 10.0 20.0 5.0", "take = 1 2 3"])
        self.assertEqual([line for line in lines if line.startswith(cs.LINES)],
                         ["frame period = 0.0166833", "typed = e38 2.500 3 111", "sounded = e10 1.500", "sounded = e03 3.000",
                          "sounded = e32 7.000 # by hand: heard"])
        self.assertEqual(sum(line.startswith("#") for line in lines), 2)


class Leftovers(unittest.TestCase):
    def blip(self, x, at, pitches=((2000.0, 0.2), (6000.0, 0.05), (9875.0, 0.03))):
        n = int(0.09 * R)
        t = np.arange(n) / R
        for hz, amp in pitches:
            x[int(at * R):int(at * R) + n] += (amp * np.exp(-t / 0.012) * np.sin(2 * np.pi * hz * t))[:, None]

    def test_a_whole_blip_is_found_and_a_high_pitch_alone_only_when_asked(self):
        x = hiss(6.0)
        self.blip(x, 2.0)
        self.blip(x, 4.0, pitches=((9875.0, 0.03),))
        wides = {"e03": BLIP}
        whole = leftovers.finds(x, wides, lone=False)
        self.assertEqual([(name, kind) for _, name, _, kind in whole], [("e03", "whole")])
        self.assertAlmostEqual(whole[0][0], 2.0, delta=0.02)
        both = leftovers.finds(x, wides, lone=True)
        self.assertEqual(len(both), 2)
        self.assertAlmostEqual(both[1][0], 4.0, delta=0.02)
        self.assertEqual(both[1][3], "alone")

    def test_lines_go_under_their_loop_and_not_twice(self):
        before = os.getcwd()
        with tempfile.TemporaryDirectory() as tmp:
            os.chdir(tmp)
            try:
                path = pathlib.Path("data/cues/zen.toml")
                path.parent.mkdir(parents=True)
                path.write_text("rate = 1.0\nloop = 10.0 20.0 5.0\ntake = 1 2 3\nloop = 30.0 40.0 5.0\nleft = e03 1.000\n")
                leftovers.write_lines("zen", {0: [(2.5, "e03")], 1: [(1.02, "e03"), (3.0, "e01")]})
                lines = path.read_text().splitlines()
            finally:
                os.chdir(before)
        self.assertEqual(lines, ["rate = 1.0", "loop = 10.0 20.0 5.0", "left = e03 2.500", "take = 1 2 3",
                                 "loop = 30.0 40.0 5.0", "left = e01 3.000", "left = e03 1.000"])


if __name__ == "__main__":
    unittest.main()
