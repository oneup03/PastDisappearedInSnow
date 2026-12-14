"""Runs of typing: found between the hits, and left alone where there are none. On made-up audio."""
import pathlib
import sys
import unittest

import numpy as np

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent.parent / "tools" / "analysis" / "clean"))

import typing_runs as tr  # noqa: E402

R = tr.R
SOUNDS = {"e37": (0.029, [1406.25, 3843.75], True), "e03": (0.018, [2000.0, 5937.5], False)}


def music(seconds, seed=1):
    """A chord that changes every half second over a little noise."""
    rng = np.random.default_rng(seed)
    t = np.arange(int(seconds * R)) / R
    x = 0.002 * rng.standard_normal(len(t))
    for i, start in enumerate(np.arange(0, seconds, 0.5)):
        on = (t >= start) & (t < start + 0.5)
        for hz in (220.0 * 2 ** (i % 5 / 12), 440.0 * 2 ** (i % 7 / 12), 880.0, 2637.0):
            x += on * 0.05 * np.sin(2 * np.pi * hz * t)
    return np.stack([x, x], axis=1)


def burst(x, at, pitches, seconds, level=0.3):
    n = int(seconds * R)
    t = np.arange(n) / R
    ramp = np.minimum(1.0, np.minimum(np.arange(n), n - 1 - np.arange(n)) / (0.002 * R))
    for k, hz in enumerate(pitches):
        x[int(at * R):int(at * R) + n] += (level / (1 + 4 * k) * ramp * np.sin(2 * np.pi * hz * t))[:, None]


def magnitudes(x):
    n, hop = tr.P["n"], tr.P["hop"]
    window = np.sqrt(0.5 - 0.5 * np.cos(2 * np.pi * np.arange(n) / n))
    return np.abs(tr.stft(x[:, 0], n, hop, window) + tr.stft(x[:, 1], n, hop, window)) / 2


def seconds(hits):
    n, hop = tr.P["n"], tr.P["hop"]
    return [(t * hop - n / 2) / R for t, _, _ in hits]


class FindHits(unittest.TestCase):
    def test_a_run_is_found_hit_by_hit(self):
        x = music(3.0)
        starts = [1.0 + 0.05 * i for i in range(8)]
        for at in starts:
            burst(x, at, SOUNDS["e37"][1], 0.029)
        found = seconds(tr.find_hits(magnitudes(x), SOUNDS))
        self.assertEqual(len(found), len(starts))
        for at, got in zip(starts, found):
            self.assertAlmostEqual(got, at + 0.0145, delta=0.008)

    def test_music_alone_has_none(self):
        self.assertEqual(tr.find_hits(magnitudes(music(4.0)), SOUNDS), [])

    def test_a_held_note_at_the_same_pitch_is_not_a_hit(self):
        x = music(3.0)
        burst(x, 1.0, SOUNDS["e37"][1], 0.6)
        self.assertEqual(tr.find_hits(magnitudes(x), SOUNDS), [])

    def test_one_hit_alone_needs_to_stand_further_out(self):
        loud, faint = music(3.0), music(3.0)
        burst(loud, 1.0, SOUNDS["e37"][1], 0.029, level=0.3)
        burst(faint, 1.0, SOUNDS["e37"][1], 0.029, level=0.004)
        self.assertEqual(len(tr.find_hits(magnitudes(loud), SOUNDS)), 1)
        self.assertEqual(tr.find_hits(magnitudes(faint), SOUNDS), [])

    def test_a_blip_counts_alone_but_not_as_part_of_a_run(self):
        x = music(3.0)
        burst(x, 1.0, SOUNDS["e03"][1], 0.018)
        hits = tr.find_hits(magnitudes(x), SOUNDS)
        self.assertEqual([name for _, name, _ in hits], ["e03"])


class Clean(unittest.TestCase):
    def test_the_run_comes_down_and_the_music_stays(self):
        x = music(3.0)
        dirty = x.copy()
        for i in range(8):
            burst(dirty, 1.0 + 0.05 * i, SOUNDS["e37"][1], 0.029)
        saved, tr.sounds_of = tr.sounds_of, lambda part: SOUNDS
        try:
            cleaned = tr.clean(dirty, "zen")
        finally:
            tr.sounds_of = saved
        a, b = int(0.95 * R), int(1.45 * R)

        def level(y):
            return 10 * np.log10(np.mean(y ** 2) + 1e-20)

        self.assertLess(level(cleaned[a:b] - x[a:b]), level(dirty[a:b] - x[a:b]) - 20)   # the typing: 20 dB down
        self.assertLess(level(cleaned[:a] - x[:a]), -100)                                 # nothing before it
        self.assertLess(level(cleaned[b + R // 10:] - x[b + R // 10:]), -100)             # or after
