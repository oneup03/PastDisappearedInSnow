#!/usr/bin/env python3
"""Which stretches of the recording to clean where the game plays it as it is: the `filter =` and
`scripted =` lines in data/cues.

Outside the loops, and inside a loop's `keep` ranges, the game plays the recording as it is
(src/audio.c PhysicalMedia). In the player's turn the game plays the player's sounds itself, so
there the recording's are the original player's, or doubles of ours. Those stretches get the
one-take filter (`filter =`), which the game renders once (src/loop_clean.c CleanStretch). Voices
stay as recorded: wherever anyone speaks is left out.

In a scripted stretch the recording's sounds are the game's own, but at the original's pace: its
text was Japanese, and the original player pressed on through the dialogue when they chose. Every
scripted stretch is a `scripted =` line: only runs of typing and the cursor's blips come off it,
by a stage that leaves voices alone, and the game makes those sounds itself there.

The turns come from a run of the game with PVS_TRACE_TURNS=1, one part a run, as a part's end
screen waits for START:

    PVS_TRACE_TURNS=1 PVS_START_PART=chu build/BsTanteiClubSNESRecomp --no-launcher \\
        --rom images/zen.sfc --script <turbo, then wait> 2> local/filter/turns_chu.log

Speech is found with faster-whisper, a development tool only. Its findings are kept beside the
logs (`--speech`), so a later run only listens again with --listen.

    filter_stretches.py zen chu kou --turns local/filter/turns_*.log \\
        --speech local/filter/speech.json --write
"""
import argparse
import json
import math
import pathlib
import re
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
PARTS = ("zen", "chu", "kou")
JOIN = 0.05          # seconds: closer than this, two raw stretches are one
SHORTEST = 2.0       # seconds: a shorter stretch isn't worth a render
SCRIPTED_JOIN = 0.5  # seconds: scripted stretches this close are one
SCRIPTED_TAIL = 1.0  # seconds the recording plays on into the turn: until the game is sure of it, and its queue has run out
LISTEN_PAD = 1.0     # of the recording either side, when listening for speech
SPEECH_BEFORE = 0.4  # seconds kept as recorded before a voice, and after it
SPEECH_AFTER = 0.6
WHISPER_RATE = 16000
VAD_THRESHOLD = 0.3  # lower than the detector's own default, as the voices are over music
VAD_SURE = 0.7       # sure enough of a voice without words, such as a laugh


def parse_cues(part, text=None):
    cues = {"loops": [], "keeps": [], "stop": None, "rate": 1.0, "offset": 0.0, "lines": []}
    if text is None:
        text = (ROOT / "data" / "cues" / f"{part}.toml").read_text()
    for line in text.splitlines(True):
        cues["lines"].append(line)
        words = line.split("#")[0].split()
        if len(words) < 3 or words[1] != "=":
            continue
        key, values = words[0], words[2:]
        loops = cues["loops"]
        if key == "loop":
            loops.append(dict(start=float(values[0]), end=float(values[1]), period=float(values[2]),
                              cleans=False, takes=[], passes=0, fade=0.0))
        elif key == "clean" and loops:
            loops[-1]["cleans"] = True
        elif key in ("copies", "bars") and loops:
            loops[-1]["cleans"] = True
        elif key == "fade" and loops:
            loops[-1]["fade"] = float(values[0])
        elif key == "take" and loops:
            loops[-1]["takes"].append((float(values[0]), float(values[1]), float(values[2]),
                                       values[3] if len(values) > 3 and values[3] != "." else None))
        elif key == "pass" and loops:
            loops[-1]["passes"] += 1
        elif key == "keep":
            cues["keeps"].append((float(values[0]), float(values[1])))
        elif key in ("stop", "rate", "offset"):
            cues[key] = float(values[0])
    return cues


def cleaned_first_pass(loop):
    """Where a cleaned one-take loop plays its render the first time through (src/audio.c CleanedUntil)."""
    if not loop["cleans"] or len(loop["takes"]) != 1 or loop["passes"] >= 2:
        return None
    phase, _, source, other = loop["takes"][0]
    start = source - phase
    if other is not None or abs(math.remainder(start - loop["start"], loop["period"])) > 1e-6:
        return None
    return start, start + loop["period"] - loop["fade"]


def subtract(spans, holes):
    out = []
    for a, b in spans:
        pieces = [(a, b)]
        for c, d in holes:
            pieces = [(x, y) for x0, y0 in pieces for x, y in ((x0, min(y0, c)), (max(x0, d), y0)) if y > x]
        out.extend(pieces)
    return out


def intersect(spans, windows):
    return [(max(a, c), min(b, d)) for a, b in spans for c, d in windows if min(b, d) > max(a, c)]


def merged(spans, gap=JOIN):
    out = []
    for a, b in sorted(spans):
        if out and a <= out[-1][1] + gap:
            out[-1][1] = max(out[-1][1], b)
        else:
            out.append([a, b])
    return [tuple(s) for s in out]


def raw_spans(cues):
    """Where linear play reads the recording as it is, in recording seconds."""
    end = cues["stop"] or 1e9
    looped = [(L["start"], L["end"]) for L in cues["loops"] if L["takes"]]
    spans = subtract([(0.0, end)], looped) + intersect(cues["keeps"], [(0.0, end)])
    rendered = [r for r in map(cleaned_first_pass, cues["loops"]) if r]
    return merged(subtract(merged(spans, 0.0), rendered), 0.0)


def player_turns(logs, part, stop):
    """The player's turns in a part, in recording seconds, from the text of PVS_TRACE_TURNS logs."""
    changes = []
    for log in logs:
        for line in log.splitlines():
            m = re.match(r"\[turns\] (\w+) clock [\d.]+ media ([\d.-]+) (\w+)", line)
            if not m or m[1] != part:
                continue
            media = float(m[2])
            if changes and media < changes[-1][0]:
                break  # the part went round again: once is enough
            changes.append((media, m[3] == "player"))
        if changes:
            break
    windows = []
    for i, (media, players) in enumerate(changes):
        if players:
            windows.append((max(media, 0.0), changes[i + 1][0] if i + 1 < len(changes) else stop))
    return windows


def scripted_stretches(turns, stop):
    """Where the game runs its script, in recording seconds: everything but the player's turns.
    A turn that flickers for a moment at a scene change doesn't split one."""
    spans = merged(subtract([(0.0, stop)], merged(turns, 0.0)), SCRIPTED_JOIN)
    return [(a, min(b + SCRIPTED_TAIL, stop)) for a, b in spans if b - a >= SHORTEST]


def clock(cues, media):
    c = cues["rate"] * media + cues["offset"]
    return f"{int(c // 60)}:{c % 60:04.1f}"


def decode(part, start, seconds):
    out = subprocess.run(["ffmpeg", "-v", "quiet", "-ss", f"{start:.3f}", "-t", f"{seconds:.3f}",
                          "-i", str(ROOT / "audio" / f"{part}.mp3"), "-ac", "1", "-ar", str(WHISPER_RATE),
                          "-f", "f32le", "-"], capture_output=True, check=True).stdout
    import numpy as np
    return np.frombuffer(out, dtype=np.float32)


def voice_places(audio):
    """Where the voice detector thinks anyone might be speaking, in seconds into `audio`, with the
    most sure it is anywhere in each."""
    import numpy as np
    from faster_whisper.vad import VadOptions, get_speech_timestamps, get_vad_model
    options = VadOptions(threshold=VAD_THRESHOLD, min_speech_duration_ms=250, min_silence_duration_ms=500, speech_pad_ms=200)
    window = 512
    probabilities = get_vad_model()(np.pad(audio, (0, window - len(audio) % window))).reshape(-1)
    places = []
    for c, d in merged([(t["start"] / WHISPER_RATE, t["end"] / WHISPER_RATE) for t in get_speech_timestamps(audio, options)], 1.0):
        inside = probabilities[int(c * WHISPER_RATE / window):max(int(d * WHISPER_RATE / window), int(c * WHISPER_RATE / window) + 1)]
        places.append((c, d, float(inside.max())))
    return places


def uncovered(spans, done):
    """What of the stretches hasn't been done yet, so a stretch that moves a little isn't done again."""
    return [(c, d) for c, d in subtract(spans, merged([tuple(s) for s in done], 0.0)) if d - c > 0.05]


def detect(part, spans, record, save):
    """The voice detector over each stretch: quick, so it goes everywhere."""
    for a, b in uncovered(spans, record["detected"]):
        start = max(a - LISTEN_PAD, 0.0)
        places = voice_places(decode(part, start, b + LISTEN_PAD - start))
        record["voices"].extend(dict(start=round(start + c, 2), end=round(start + d, 2), sure=round(sure, 3)) for c, d, sure in places)
        record["detected"].append([round(a, 2), round(b, 2)])
        save()


def listen(part, spans, model, record, save):
    """What faster-whisper hears wherever the detector found a place a voice might be, in
    recording seconds. Each stretch is saved as it's done, so a run that stops can carry on."""
    for a, b in uncovered(spans, record["heard"]):
        places = [v for v in record["voices"] if v["end"] > a - LISTEN_PAD and v["start"] < b + LISTEN_PAD]
        found = []
        for v in places:
            c = max(v["start"] - 0.5, 0.0)
            clip = decode(part, c, v["end"] + 0.5 - c)
            segments, _ = model.transcribe(clip, language="ja", beam_size=5, temperature=0.0, vad_filter=False,
                                           condition_on_previous_text=False, word_timestamps=True)
            for s in segments:
                words = [w for w in (s.words or []) if w.probability >= 0.3]
                if not words:
                    continue
                found.append(dict(start=round(c + words[0].start, 2), end=round(c + words[-1].end, 2),
                                  text=s.text.strip(), no_speech=round(s.no_speech_prob, 3),
                                  logprob=round(s.avg_logprob, 3), compression=round(s.compression_ratio, 2)))
        record["segments"].extend(found)
        record["heard"].append([round(a, 2), round(b, 2)])
        save()
        print(f"  {part} {a:8.1f}-{b:8.1f}: {len(places)} places a voice might be, {len(found)} segments heard", flush=True)


# What Whisper writes when it hears music and nobody: the ends of videos it learnt from.
HALLUCINATIONS = ("ご視聴", "字幕", "チャンネル登録", "最後までご覧")
HALLUCINATED_ALONE = ("エンディング", "おわり", "終わり")


def is_words(segment):
    """Whisper also hears words in music. Real words are confident and don't repeat themselves.
    How sure it is that nobody speaks says little over music, unless the words are doubtful too."""
    text = segment["text"].strip(" 。、")
    if any(phrase in text for phrase in HALLUCINATIONS) or text in HALLUCINATED_ALONE or segment["compression"] >= 2.4:
        return False
    return segment["logprob"] > -0.5 or (segment["no_speech"] < 0.6 and segment["logprob"] > -1.0)


def voices(record, a, b):
    """Where anyone speaks, laughs or calls out between a and b: where the detector is sure on its
    own, or where Whisper makes out words, which also catches a voice it's less sure of."""
    words = [s for s in record["segments"] if is_words(s) and s["end"] > a and s["start"] < b]
    places = [v for v in record["voices"] if v["end"] > a and v["start"] < b]
    found = [(v["start"], v["end"]) for v in places
             if v["sure"] >= VAD_SURE or any(w["end"] > v["start"] and w["start"] < v["end"] for w in words)]
    return merged(found + [(w["start"], w["end"]) for w in words], 0.0), words


def write_lines(part, cues, stretches, scripted=()):
    """The filter lines, worked out again, and any written by hand kept as they are."""
    by_hand = [line for line in cues["lines"] if line.startswith("filter = ") and "# by hand" in line]
    lines = [line for line in cues["lines"] if not line.startswith(("filter = ", "scripted = "))]
    where = next((i for i, line in enumerate(lines) if line.startswith("loop = ")), len(lines))
    lines[where:where] = ([f"filter = {a:.4f} {b:.4f}\n" for a, b in stretches] + by_hand
                          + [f"scripted = {a:.4f} {b:.4f}\n" for a, b in scripted])
    (ROOT / "data" / "cues" / f"{part}.toml").write_text("".join(lines))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("parts", nargs="+", choices=PARTS)
    ap.add_argument("--turns", nargs="+", required=True, help="PVS_TRACE_TURNS logs")
    ap.add_argument("--speech", type=pathlib.Path, required=True, help="what was heard, kept between runs")
    ap.add_argument("--listen", action="store_true", help="listen again, even where it's been done")
    ap.add_argument("--no-listen", action="store_true", help="only what's been heard: stop if a stretch hasn't been")
    ap.add_argument("--model", default="small")
    ap.add_argument("--threads", type=int, default=2)
    ap.add_argument("--write", action="store_true")
    args = ap.parse_args()
    heard = json.loads(args.speech.read_text()) if args.speech.exists() else {}
    save = lambda: args.speech.write_text(json.dumps(heard, ensure_ascii=False, indent=1))  # noqa: E731
    model = None
    for part in args.parts:
        cues = parse_cues(part)
        turns = player_turns([pathlib.Path(log).read_text(errors="replace") for log in args.turns], part, cues["stop"] or 1e9)
        if not turns:
            sys.exit(f"{part}: no turns in the logs")
        candidates = [(a, b) for a, b in merged(intersect(raw_spans(cues), turns)) if b - a >= SHORTEST]
        if args.listen:
            heard.pop(part, None)
        record = heard.setdefault(part, {})
        for key in ("detected", "voices", "heard", "segments"):
            record.setdefault(key, [])
        undone = uncovered(candidates, record["heard"])
        if undone and args.no_listen:
            sys.exit(f"{part}: {len(undone)} stretches not listened to yet")
        detect(part, candidates, record, save)
        if undone:
            if model is None:
                from faster_whisper import WhisperModel
                model = WhisperModel(args.model, device="cpu", compute_type="int8", cpu_threads=args.threads)
            listen(part, candidates, model, record, save)
        stretches = []
        report = []
        for a, b in candidates:
            spoken, words = voices(record, a, b)
            holes = merged([(c - SPEECH_BEFORE, d + SPEECH_AFTER) for c, d in spoken], 0.0)
            inside = [(c, d) for c, d in subtract([(a, b)], holes) if d - c >= SHORTEST]
            stretches.extend(inside)
            report.append((a, b, inside, spoken, words))
        total = sum(b - a for a, b in stretches)
        print(f"== {part}: {len(stretches)} stretches, {total / 60:.1f} min, from {sum(b - a for a, b in candidates) / 60:.1f} min "
              f"of the recording as it is in the player's turn")
        for a, b, inside, spoken, words in report:
            print(f"  {clock(cues, a):>7}-{clock(cues, b):>7}  {a:8.2f}-{b:8.2f} ({b - a:5.1f} s): "
                  + (f"filter {sum(d - c for c, d in inside):5.1f} s" if inside else "left as recorded"))
            for c, d in spoken:
                said = " / ".join(w["text"][:30] for w in words if w["end"] > c and w["start"] < d)
                print(f"      voice {c:8.2f}-{d:8.2f}  {said or '(no words)'}")
        scripted = scripted_stretches(turns, cues["stop"] or max(b for _, b in turns))
        print(f"  scripted: {len(scripted)} stretches, {sum(b - a for a, b in scripted) / 60:.1f} min")
        if args.write:
            write_lines(part, cues, stretches, scripted)
            print(f"  wrote {len(stretches)} filter and {len(scripted)} scripted lines to data/cues/{part}.toml")


if __name__ == "__main__":
    main()
