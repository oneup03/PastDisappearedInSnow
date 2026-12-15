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


WIDES = {"e37": (0.029, [(1375.0, 0.0), (1500.0, -8.0), (3875.0, -15.0)]),
         "e03": (0.090, [(2000.0, 0.0), (6000.0, -13.0), (9875.0, -18.0)])}


def level(y):
    return 10 * np.log10(np.mean(y ** 2) + 1e-20)


def clean(x, cues=()):
    """tr.clean with the made-up sounds in place of data/cues/sounds.toml."""
    saved = tr.sounds_of, tr.wides_of, tr.sounds_pitches
    tr.sounds_of, tr.wides_of, tr.sounds_pitches = (lambda part: SOUNDS), (lambda part: WIDES), (lambda part, name: SOUNDS[name][1])
    try:
        return tr.clean(x, "zen", cues=cues)
    finally:
        tr.sounds_of, tr.wides_of, tr.sounds_pitches = saved


class Clean(unittest.TestCase):
    def test_the_run_comes_down_and_the_music_stays(self):
        x = music(3.0)
        dirty = x.copy()
        for i in range(8):
            burst(dirty, 1.0 + 0.05 * i, SOUNDS["e37"][1], 0.029)
        cleaned = clean(dirty)
        a, b = int(0.95 * R), int(1.45 * R)

        self.assertLess(level(cleaned[a:b] - x[a:b]), level(dirty[a:b] - x[a:b]) - 20)   # the typing: 20 dB down
        self.assertLess(level(cleaned[:a] - x[:a]), -100)                                 # nothing before it
        self.assertLess(level(cleaned[b + R // 10:] - x[b + R // 10:]), -100)             # or after

    def test_a_hit_that_isnt_counted_comes_off_when_its_known(self):
        x = music(3.0)
        dirty = x.copy()
        burst(dirty, 1.2, SOUNDS["e37"][1], 0.029, level=0.002)   # alone, and not far enough out to count alone
        a, b = int(1.15 * R), int(1.3 * R)
        self.assertEqual(tr.find_hits(magnitudes(dirty), SOUNDS), [])
        self.assertLess(level(clean(dirty)[a:b] - dirty[a:b]), -100)                      # not counted: left as it is
        known = clean(dirty, cues=[(1.2145, "e37")])
        self.assertLess(level(known[a:b] - x[a:b]), level(dirty[a:b] - x[a:b]) - 3)       # known: it comes down
        self.assertLess(level(known[:a] - x[:a]), -100)

    def test_a_known_blip_comes_off_to_the_end_of_its_ring(self):
        x = music(3.0)
        dirty = x.copy()
        n = int(0.09 * R)
        t = np.arange(n) / R
        for hz, amp in ((2000.0, 0.2), (9875.0, 0.03)):
            dirty[int(1.2 * R):int(1.2 * R) + n] += (amp * np.exp(-t / 0.02) * np.sin(2 * np.pi * hz * t))[:, None]
        cleaned = clean(dirty, cues=[(1.209, "e03")])
        tail = slice(int(1.23 * R), int(1.28 * R))   # after a text sound's 18 ms: only the ring is left here
        self.assertLess(level(cleaned[tail] - x[tail]), level(dirty[tail] - x[tail]) - 10)

    def test_a_note_that_starts_under_a_known_hit_keeps_its_edge(self):
        x = music(3.0)
        t = np.arange(len(x)) / R
        x += ((t >= 1.2) * 0.2 * np.sin(2 * np.pi * 1400.0 * t))[:, None]   # a note at the sound's pitch, from 1.2 s
        cleaned = clean(x, cues=[(1.2, "e37")])
        after = slice(int(1.21 * R), int(1.25 * R))
        self.assertLess(abs(level(cleaned[after]) - level(x[after])), 1.0)


class After(unittest.TestCase):
    def test_text_ends_half_a_hit_on_and_a_blip_where_its_ring_does(self):
        hop = tr.P["hop"]
        self.assertEqual(tr.after_of(SOUNDS["e37"], WIDES["e37"], tr.P, R, hop), 9)
        self.assertEqual(tr.after_of(SOUNDS["e03"], WIDES["e03"], tr.P, R, hop), round((0.090 - 0.009 + 0.004) * R / hop))
        self.assertEqual(tr.after_of(None, WIDES["e37"], tr.P, R, hop), 9)   # a cue: by its ring alone
