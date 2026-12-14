"""Which stretches of the recording get filtered in the player's turn, on made-up cue files."""
import pathlib
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent.parent / "tools" / "analysis"))

import filter_stretches as fs  # noqa: E402

CUES = """rate = 1.0
offset = 0.0
stop = 1000.0
loop = 100.000000 200.0000 50.000000
pass = zen 1.0 1.0 0.0 100.0
pass = zen 1.0 1.0 0.0 150.0
take = 0.000000 50.000000 100.000000
keep = 120.0000 125.0000
loop = 300.000000 500.0000 100.000000
clean = filter
fade = 2
take = 0.000000 100.000000 300.000000
keep = 300.0000 500.0000
"""

TURNS = """[audio] zen: 1 frames at 32000 Hz
[turns] zen clock 0.70 media 0.70 player
[turns] zen clock 50.00 media 50.00 scripted
[turns] zen clock 110.00 media 110.00 player
[turns] zen clock 600.00 media 600.00 scripted
[turns] zen clock 0.70 media 0.70 player
"""


class RawSpans(unittest.TestCase):
    def test_follows_the_game(self):
        spans = fs.raw_spans(fs.parse_cues("zen", CUES))
        # Before the first loop, its keep, between the loops, a cleaned one-take track's keep once
        # its first time through (up to its fade) is over, and after the last loop.
        self.assertEqual(spans, [(0.0, 100.0), (120.0, 125.0), (200.0, 300.0), (398.0, 1000.0)])


class PlayerTurns(unittest.TestCase):
    def test_reads_the_first_time_through(self):
        turns = fs.player_turns([TURNS], "zen", 1000.0)
        self.assertEqual(turns, [(0.7, 50.0), (110.0, 600.0)])

    def test_other_parts_are_not_read(self):
        self.assertEqual(fs.player_turns([TURNS], "chu", 1000.0), [])


class Spans(unittest.TestCase):
    def test_subtract(self):
        self.assertEqual(fs.subtract([(0, 10)], [(2, 3), (5, 6)]), [(0, 2), (3, 5), (6, 10)])

    def test_merged_joins_what_nearly_touches(self):
        self.assertEqual(fs.merged([(5, 6), (0, 2), (2.01, 3)]), [(0, 3), (5, 6)])

    def test_only_what_moved_is_done_again(self):
        done = [[0.0, 10.0], [20.0, 30.0]]
        self.assertEqual(fs.uncovered([(0.02, 10.03), (18.0, 30.0)], done), [(18.0, 20.0)])


class Voices(unittest.TestCase):
    @staticmethod
    def words(text, logprob=-0.3, no_speech=0.7, compression=1.2, start=10.0, end=12.0):
        return dict(text=text, logprob=logprob, no_speech=no_speech, compression=compression, start=start, end=end)

    def test_confident_words_count_over_music(self):
        self.assertTrue(fs.is_words(self.words("じゃあ行ってきます")))

    def test_doubtful_words_need_a_voice(self):
        self.assertFalse(fs.is_words(self.words("お疲れ様でした", logprob=-0.95, no_speech=0.7)))
        self.assertTrue(fs.is_words(self.words("お疲れ様でした", logprob=-0.95, no_speech=0.3)))

    def test_what_whisper_writes_over_music(self):
        self.assertFalse(fs.is_words(self.words("ご視聴ありがとうございました")))
        self.assertFalse(fs.is_words(self.words("はっはっはっ", compression=27.9)))

    def test_a_laugh_is_a_voice(self):
        record = {"voices": [dict(start=20.0, end=24.0, sure=0.9), dict(start=30.0, end=31.0, sure=0.4)],
                  "segments": [self.words("はっはっはっ", compression=27.9, start=20.0, end=24.0)]}
        spoken, _ = fs.voices(record, 0.0, 40.0)
        self.assertEqual(spoken, [(20.0, 24.0)])

    def test_words_confirm_a_doubtful_voice(self):
        record = {"voices": [dict(start=9.5, end=13.0, sure=0.4)], "segments": [self.words("はい")]}
        spoken, _ = fs.voices(record, 0.0, 40.0)
        self.assertEqual(spoken, [(9.5, 13.0)])


if __name__ == "__main__":
    unittest.main()


class WriteLines(unittest.TestCase):
    def test_keeps_lines_written_by_hand(self):
        import tempfile
        text = "rate = 1.0\nfilter = 1.0000 5.0000\nfilter = 7.0000 7.5000 # by hand: a short one\n" + CUES
        with tempfile.TemporaryDirectory() as folder:
            root = pathlib.Path(folder)
            (root / "data" / "cues").mkdir(parents=True)
            saved, fs.ROOT = fs.ROOT, root
            try:
                fs.write_lines("zen", fs.parse_cues("zen", text), [(10.0, 20.0)])
            finally:
                fs.ROOT = saved
            lines = (root / "data" / "cues" / "zen.toml").read_text().splitlines()
        filters = [line for line in lines if line.startswith("filter = ")]
        self.assertEqual(filters, ["filter = 10.0000 20.0000", "filter = 7.0000 7.5000 # by hand: a short one"])
        self.assertLess(lines.index(filters[-1]), next(i for i, line in enumerate(lines) if line.startswith("loop = ")))


class Scripted(unittest.TestCase):
    def test_everything_but_the_turns(self):
        turns = [(10.0, 50.0), (50.2, 80.0), (81.0, 81.5), (120.0, 200.0)]
        # The flicker at 50 doesn't make a stretch; the gap from 80 to 120 is one, across the short turn in it.
        # Each runs on a little into the turn after it, as the recording does.
        self.assertEqual(fs.scripted_stretches(turns, 230.0), [(0.0, 11.0), (80.0, 121.0), (200.0, 230.0)])
