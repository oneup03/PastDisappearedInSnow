# Investigation music: cleaning status

Where each looping track stands, so any of them can be revisited. Times are in seconds of
that part's recording (`audio/<part>.mp3`). "Into the loop" times count from the loop's start.
Loop numbers are the order of `loop =` lines in `data/cues/<part>.toml`.

## How a track gets cleaned

All cleaning happens on the player's machine, from the numbers in `data/cues/`: the game renders
each loop once (`src/loop_render.c`, `src/loop_clean.c`). The tools below find those numbers, and
the ones in `tools/analysis/clean/` also write MP3s of their result, for listening.

| Method | When | Tool |
|---|---|---|
| **Repeats** | The track comes round again, in this recording or another. Each slice reads whichever pass has nothing over it. | `tools/analysis/match_effects.py` |
| **Suite** | The opening track: three sections in a different order in each part, rebuilt as one cycle. | `match_effects.py`, `suite =` line |
| **Two takes** | One pass of the track in each of two recordings. Cuts between them, and the render replaces each known player sound from the other take. | `tools/analysis/two_takes.py` |
| **Copies** | The music repeats within one take: its own exact repeat (`copies =`), or its bars (`bars =`). Pitch by pitch, a point that stands clearly above its copy reads the copy, or comes down to the bars' level if it's brief like a beep. A copy counts only where the two match closely over 3 s, which the player's sounds over either can spoil; `bass copies =` judges that on the bass instead (50 to 200 Hz, over 0.6, gaps up to 2 s closed), which typing hardly reaches, and doesn't read a bass copy where it has a hole from the MP3 encoder (most of 1.5 to 7 kHz suddenly 15 dB down, as beside a loud alarm). | `clean/self_similar.py` finds the lags, `clean/copy_merge.py` |
| **Filter** | One take with the player's sounds on it (`clean = filter`). Each known sound's pitches are found where they jump out together, and brought down to the level around them. Typing runs are learnt and taken off as they go. | `clean/one_take_filter.py`, with the pitches in `data/cues/sounds.toml` from `clean/export_sounds.py` |
| **Runs of typing** | Every render, and every stretch played from the recording, before anything else and once more after the filter. `own =` lists moments in a loop that pass for typing but are the broadcast's own: the birdsong track's trills, known because both recordings have them at the same instant. The text sounds come 50 ms apart and most last 29 ms, so a run of them fills the filter's 32 ms window and reads as one held note; through an 8 ms window each hit stands 30 dB over the gaps beside it. A hit is a text sound's main pitch out of the gap either side, with another of its pitches or further out alone; hits count in runs of three within 0.36 s, or alone at 24 dB, which is how the cursor's blips go. Renders and filtered stretches, which are music, use a lower bar (8 dB, alone at 20) that still finds nothing in clean music. Scripted stretches have narration: there the lower bar counts only in a run with a hit at the first bar, and a hit alone needs 24 dB. A hit comes off at every pitch the sound has (`pitches =` in `data/cues/sounds.toml`, from 125 Hz up), down to what each holds in the gaps beside it, for as long as the sound rings; anything else that stands 6 dB over the gaps comes down too; and for a moment at the hit's start and end, where it clicks, nothing stays above the most the gaps reach. A one-take loop has its runs taken off before it's patched from its copies, and again after. | `clean/typing_runs.py`; `clean/audit_renders.py` lists what the same test still finds in the renders; `clean/clean_file.c` runs the game's own cleaning over a file |
| **Known sounds** | A scripted stretch. The game types its text and sounds its alarm and jingles on its own there, so a run of the game with nobody playing asks for the same sounds as the recorded player's game did, only up to two seconds earlier, by a different amount after each wait. Each run of text is slid along the recording to where it fits and listed (`typed =`), with the alarms, jingles and blips found near (`sounded =`), and the game takes them off by time instead of looking for them: a short sound as a hit, at its own pitches only; a longer one by its tracks (`track =`: which pitches it holds and when), each track's share of the sound's level on this recording coming off in power. `left =` lists what's still in a loop's render, by its time. | `tools/analysis/cue_sounds.py` from a trace in Japanese (`PVS_LANGUAGE=ja PVS_TRACE_SOUND=1`); `clean/audit_cues.py` shows what each still shows after; `clean/leftovers.py` |
| **Long sounds** | The alarm and others too long for the filter's window (with the filter, or alone as `clean = long`). | `clean/long_sounds.py`; `clean/scan_long_sounds.py` lists where any are left in the renders |
| **Borrow** | Every pass has the same voice over a stretch, but the music comes round again within the track. After the first time through, that stretch reads it from there in the clean pass (`borrow = <from> <to> <source>`), crossing in and out over 0.3 s. | By hand: a chroma match within the render, then the lag by cross-correlation |
| **One take** | Only one pass anywhere. A loop with a fade for holds. Once cleaned, the first time through plays the cleaned render too, up to the fade. | `tools/analysis/soft_loop.py` |

Dialogue is never cut. While a scene's opening, a timed event or its deadline plays, the game plays
the recording, voices and all (`scripted =` lines). The game's own sounds are on it there, but at
the original's pace: its text was Japanese, the recorded game ran up to two seconds behind this
one, and the original player pressed on through the dialogue when they chose. So the game's sounds
come off those stretches, by the times a trace of the game gives for them and by the one stage
that leaves a voice alone, and the game makes them itself: the typing, the cursor's blips, the
alarm and the jingles. A burst of noise, a long effect or a tune from the sound chip can't be taken
off that way: those stay on the recording, and the game keeps quiet for them. In the player's turn
the game makes all its own sounds, and plays the scene's loop, from wherever its phase has got to,
even before or after its span. Within a turn, a repeating
track plays the recording wherever there is dialogue (`keep` ranges), and a hold plays a clean pass
without it wherever another pass has none, or, where every pass has a voice, wherever the music
comes round again in the track. On one-take tracks the first time through plays the cleaned render
up to its fade, so the filter runs under any dialogue there, taking off only the player's sounds.

## What the audit finds

`tools/analysis/clean/audit_renders.py` runs the runs stage's own test over every render. On clips
marked up by ear, its hits fell in almost exactly the seconds written down, so it stands in for a
first listen. It can't hear what that stage isn't built for: the alarm, doors,
footsteps and jingles, or a text sound with one low pitch.

| | Before (2026-12-09) | Now (2026-12-14) |
|---|---|---|
| Zenpen's 8 loops, 21.8 min | 543 hits at the first bar, 799 at the lower | none |
| Chuuhen's 14 loops, 29.8 min | 471, 789 | 22, 35: the birdsong's own trills, kept |
| Kouhen's 7 loops, 17.1 min | 213, 347 | 30, 45: the same |
| Four clips of Zenpen as the game plays it, 12.2 min | about 330 at the first bar | 0, and 6 at the lower |

So the notes in the tables below about typing and beeps left in a track are from before this, and
most no longer hold; they stay until someone has listened again.

That test turned out to hear only part of it. Scored against a trace of the game's own sounds, it
found a quarter of the typing in an event with narration over it and a third under loud music: a
hit's main pitch is hidden there, and what the ear picks out is its upper pitches and the click at
each end. `clean/audit_cues.py` measures the sounds now listed by time, at the moment each is
listed for, on the recording and in the game's renders (2026-12-14, later; under 2 dB is what any
moment shows, and for the alarm 4 to 8 dB):

| | Typed characters listed | Show on the recording | Still show in the renders | Cursor blips | Alarm |
|---|---|---|---|---|---|
| Zenpen | 916 | 559 | 160 | 10.2 dB to 2.1 | 15.9 dB to 7.4 |
| Chuuhen | 994 | 625 | 188 | 13.8 dB to 4.7 | 20.8 dB to 11.2 |
| Kouhen | 410 | 281 | 73 | 12.3 dB to 5.7 | 21.0 dB to 11.6 |

Most of what still shows is in the few stretches where the recorded game was typing other text
than the trace has (Zenpen 20:40 to 22:20), which only the runs stage reaches. Not listed, so still
on the recording: runs of text the trace has but the recording doesn't show (a third of them), a
burst of noise (e11), long effects and the sound chip's tunes. The loops at the runs stage's own
test: Zenpen 1 hit at the first bar and 1 at the lower, Chuuhen 22 and 45, Kouhen 31 and 48, all
but 9 of them the birdsong's own trills.

## Repeating tracks

| Part / loop | Start | Period | Method | Status |
|---|---|---|---|---|
| zen 0, chu 0, kou 0 | 187.9, 97.7, 192.0 | 118.5 | Suite | Better than before. Effects remain into the loop at 41 (faint typing), 49 (timer beep), 52 to 63, and from 106 on, where only one pass exists. A sound like an ending at 106.8 is in every pass. Kouhen: a rough transition at 33. |
| zen 1 | 404.7 | 144.3 | Repeats | Beeps and typing from 142 into the loop to its end. Soundtrack version: Utsugi Detective Agency. |
| zen 6 | 2816.0 | 144.3 | Repeats (zen 1's takes) | Scene 11's turn. The broadcast plays one pass of this performance from 2816.04, then two other performances of the tune (from about 2960, and the old single-take loop from 3166.3) with typing all through them and no second take of either. The whole turn now plays this one, so it carries straight on from the recording as the turn starts. |
| zen 2 | 907.5 | 136.5 | Repeats | Beeps and typing at 6 to 13, 16, 19 into the loop. Percussion changes between recordings. |
| zen 3 | 1480.3 | 143.7 | Repeats, borrow, filter | Every pass opens with a scene's dialogue at 0 to 27, so later passes repeated the grandmother's lines. The track is two halves of the same music, so 0 to 27.9 now reads 71.85 on. Beeps at 54, typing and beeps at 75 to 77 and 90 to 91 are in every pass, so the filter now runs over the whole pass: it takes about -20 dB off throughout, so this waits on a listen. The sound at 75 to 79 in every pass has no words, and is probably the music's own. Soundtrack version: Memories. |
| zen 7 | 3335.6 | 48.4 | As broadcast | Nobody can act in the ending, so it never holds and the original player made no sounds: the whole span is a `keep`. The render repeated the opening dialogue in the third pass, over the end screen. Only the first pass in this recording has a voice; the other passes with one were Chuuhen's and Kouhen's endings. |
| chu 3 | 979.5 | 136.5 | Repeats | A beep at 32 into the loop. Percussion changes, not too bad. |
| chu 12 | 2777.7 | 144.3 | Repeats | Beeps and typing at 30 to 34 into the loop. Soundtrack version: Utsugi Detective Agency. |
| chu 13 | 3267.3 | 42.4 | Repeats | Approved. |
| kou 1 | 702.9 | 71.9 | Repeats | Typing and beeps at 60 to 63 into the loop. Soundtrack version: Memories. |
| kou 4 | 1598.5 | 136.5 | Repeats | A dip at 12, beeps at 58 to 60 and 112 into the loop. Percussion changes, not too bad. |
| kou 6 | 2598.7 | 144.3 | Repeats | A beep at 80 into the loop. Soundtrack version: Utsugi Detective Agency. |

## Tracks with fewer passes

| Part / loop | Start | Length | Method | Status |
|---|---|---|---|---|
| zen 4 (E) | 1849.6 | 241 | Runs, bass copy, bars (every 16.04 s), then filter | The track comes round from 2090.15, the same music wherever the bass agrees: about 0 to 4, 21 to 33, 39 to 53, 55 to 69, 85 to 115 into the loop. There the second pass takes the typing off (`bass copies = 240.555125`); 50 to 70 and 94 came out clean, and the doorbell at 46 to 48. Typing at 98 is quieter but still there, and faint typing at 106 to 111, where both passes have some. From 136 on there's one take, filtered only. |
| zen 5 (Z9) | 2283.4 | 334 | Copies, then filter | Repeats within itself every 142.24 s from 48 to 174 s in; that stretch reads from its copy, and the filter does the rest. Alarms at 16.5 and 326.8 taken off. Accepted: effects gone or much quieter. |
| chu 1 (haze) | 559.7 | 132 | Bars (every 8.99 s), then filter | Accepted for now; the bars hold only briefly here, so it's mostly the filter. Earlier review heard beeps at 10, 16, 19, 48, 57, 70, 79 to 80, 83, 91, 94, 104 to 108, 114 to 116 in. Soundtrack version: Tension, in holds. |
| chu 2 (sparse) | 727.8 | 132 | Copies, then filter | Repeats within itself every 71.6 s over part of its length; reads from that copy, then the filter. Accepted. |
| chu 4 (C7) | 1265.1 | 83 | One take | Filtered. Still heard: a click-like typing at 10 to 12, beep at 52, typing at 32. The clicks are like the track's own percussion. |
| chu 5 (C9) | 1435.7 | 200 | Copies, then filter | Repeats every 114.63 s over its first 85 s; reads from that copy, then the filter. Accepted. |
| chu 6 (C10) | 1717.0 | 233 | Two takes (Kouhen 1280.09), then filter | Rebuilt from both recordings. Accepted. |
| chu 7 / kou 5 | 1981.6 / 1918.6 | 280 | Two takes, then long sounds | The track with birdsong over it. An alarm at 270 taken off. |
| chu 8 (C12) | 2133.6 | 152 | One take | Filtered; passes for now. |
| chu 9, 10 (C12 a, b) | 2616.0, 2639.0 | 12, 46 | One take | Filtered; passes for now. |
| chu 11 (C12 c) | 2697.8 | 76 | Bars (every 8.99 s), then filter | Accepted for now. Alarms at 20.7 and 65.4 taken off. Soundtrack version: Tension, in holds. |
| kou 2 (K5) | 1281.0 | 112 | Two takes (Chuuhen 1717.96), then filter | Rebuilt from both recordings. Accepted. |
| kou 3 (K6) | 1406.8 | 160 | Two takes (Chuuhen 1843.77) for its first 108 s, then one take; then filter | Rebuilt. Accepted. |

The same performance lies 436.929 s earlier in Kouhen than in Chuuhen across C10, K5 and K6.

`scan_long_sounds.py` over every render finds nothing else that stands as clear as the alarms
(20 dB or more). Weaker matches, 12 to 18 dB, are listed by it throughout and sound like the music
itself so far; any of them is worth checking by ear if an alarm is heard.
Tracks marked as matching another tune by ear or by pitch but not sample for sample (haze, C7,
C12 c, E, Z11) were checked and are different performances, so they can't be used to clean.

## Music in the player's turn

Between the looping tracks, and wherever a `keep` range plays the recording as it is, the
recording's typing and beeps are the game's own while a scene plays out. In the player's turn
they aren't: the game plays the player's own sounds then, so what the recording has there is the
original player's, or a double of ours. Each part's practice session at the start is all of this.

Those stretches are listed in the cue files (`filter =`), and the game runs the one-take filter
over them, once, beside the loops. Wherever anyone speaks, the recording stays as it is.
`tools/analysis/filter_stretches.py` finds them: where linear play reads the recording, during
the player's turn (from a run with `PVS_TRACE_TURNS=1`), less wherever faster-whisper hears
speech.

## Soundtrack versions

`data/soundtrack/tracks.toml` maps Utsugi Detective Agency, Memories and Tension to the loops
above, from the Super Famicom album (1998) or the Switch remakes (2021). "In holds" means the
first time through plays entirely as recorded, so the album version only plays during a hold.
Possible further matches by pitch, not confirmed: The Girl of the Legend (zen 5, chu 5) and
Investigation (chu 7, kou 5).
