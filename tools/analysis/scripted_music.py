#!/usr/bin/env python3
"""Find the scripted stretches where the broadcast goes on with the loop's own music.

    scripted_music.py <zen|chu|kou>... [--write] [--report]

In most events during play, all the recording has is the scene's loop, in step, under the game's own
sounds. There the loop's clean pass can play on and the game can make every sound itself, so the
recorded player's typing can't come through at all. Each second of each `scripted =` line inside a
loop is compared with the loop's render (audio/loops, so the game has to have made them) in the bass
and low mids, under the typing. Stretches that match become `music = <from> <to>` lines.

--report lists what else stands out of the music there, less what `typed =` and `sounded =` lines
say the game made, to be sure nothing of the broadcast's own goes with it. Run under a memory cap.
"""
import argparse
import json
import pathlib
import re
import subprocess

import numpy as np

ROOT = pathlib.Path(__file__).resolve().parents[2]
RATES = {"zen": 32000, "chu": 32000, "kou": 48000}
LOW = 2000                       # samples a second for the comparison
BANDS = [(40, 200), (200, 520)]  # Hz: under the text sounds
MOST_LAG = 0.04                  # seconds the broadcast may be off the loop's beat
MATCH, SURE = 0.5, 0.65          # correlation a second has to reach, and the stretch's median
GAP = 3                          # seconds under MATCH, with the game's louder sounds on them, to go over
SHORTEST = 3.0
OTHERS = 2                       # this many moments of something low that isn't the game's: leave the stretch be
NOTE = "# Scripted stretches with only the loop's own music and the game's sounds on them, by tools/analysis/scripted_music.py.\n"


def decode(part, rate):
    out = subprocess.run(["ffmpeg", "-loglevel", "fatal", "-i", str(ROOT / f"audio/{part}.mp3"), "-ac", "1", "-ar", str(rate),
                          "-f", "s16le", "-"], stdout=subprocess.PIPE, check=True).stdout
    return np.frombuffer(out, np.int16)


def render(part, loop, number):
    """A loop's clean pass, in mono."""
    pcm = np.fromfile(ROOT / f"audio/loops/{part}_{number}.pcm", np.int16)
    count = round(loop[2] * RATES[part]) * 2
    return pcm[len(pcm) - count:].reshape(-1, 2).mean(1).astype(np.float32)


def resampled(x, rate):
    out = subprocess.run(["ffmpeg", "-loglevel", "fatal", "-f", "f32le", "-ac", "1", "-ar", str(rate), "-i", "-", "-ar", str(LOW),
                          "-f", "f32le", "-"], input=x.tobytes(), stdout=subprocess.PIPE, check=True).stdout
    return np.frombuffer(out, np.float32)


def band(x, low, high):
    size = 1 << int(np.ceil(np.log2(len(x))))
    f, hz = np.fft.rfft(x, size), np.fft.rfftfreq(size, 1 / LOW)
    f *= 1 / (1 + (low / np.maximum(hz, 1e-3)) ** 8) / (1 + (hz / high) ** 16)
    return np.fft.irfft(f, size)[:len(x)].astype(np.float32)


def lines(text, key, count):
    return [tuple(map(float, m)) for m in re.findall(f"^{key} = " + " ".join([r"([\d.]+)"] * count), text, re.M)]


def matches(recording, loops, renders, start, stop):
    """(second, correlation, lag in seconds, loop) for each second of the stretch that's in a loop."""
    found = []
    for at in np.arange(start, stop - 0.5, 1.0):
        number = next((i for i, (a, b, _) in enumerate(loops) if a <= at and at < b), None)
        if number is None:
            found.append((at, 0.0, 0.0, None))
            continue
        begin, _, period = loops[number]
        place, here, half = int(((at - begin) % period) * LOW) + 4 * LOW, int(at * LOW), LOW // 2
        best = (-1.0, 0)
        for lag in range(-int(MOST_LAG * LOW), int(MOST_LAG * LOW) + 1, 2):
            score = 0
            for z in range(len(BANDS)):
                a = recording[z][here - half:here + LOW + half]
                b = renders[number][z][place - half + lag:place + LOW + half + lag]
                score += float((a * b).sum() / np.sqrt((a * a).sum() * (b * b).sum() + 1)) / len(BANDS)
            best = max(best, (score, lag))
        found.append((at, best[0], best[1] / LOW, number))
    return found


def stretches(found, speech):
    """Runs of matching seconds, over short gaps, clear of speech."""
    def talking(at):
        return any(a < at + 1 and b > at for a, b in speech)
    good = [(m[1] >= MATCH, m) for m in found]
    runs, run, missed = [], [], 0
    for ok, m in good + [(False, (1e9, 0, 0, None))]:
        stop = m[3] is None or talking(m[0]) or (run and run[-1][3] != m[3])
        if ok and not stop:
            run.append(m)
            missed = 0
            continue
        missed += 1
        if run and (stop or missed > GAP):
            runs.append([r for r in run])
            run = []
        elif run:
            run.append(m)
    for run in runs:
        while run and run[-1][1] < MATCH:
            run.pop()
    return [r for r in runs if len(r) >= SHORTEST and np.median([m[1] for m in r]) >= SURE]


def extras(part, native, loops, clean, run, cues):
    """Moments where the recording stands out of the loop's clean pass and no listed sound says why."""
    rate, size, hop = RATES[part], 2048, 1024
    a, b = run[0][0], run[-1][0] + 1
    begin, _, period = loops[run[0][3]]
    lag = np.median([m[2] for m in run])
    x = native[int(a * rate):int(b * rate)].astype(np.float32)
    first = int(round(((a - begin) % period + lag) * rate))
    y = clean[(first + np.arange(len(x))) % len(clean)]
    window = np.hanning(size)
    edges = np.geomspace(60, 9000, 17)
    hz = np.fft.rfftfreq(size, 1 / rate)
    def levels(s):
        n = (len(s) - size) // hop + 1
        p = np.abs(np.fft.rfft(np.stack([s[i * hop:i * hop + size] for i in range(n)]) * window, axis=1)) ** 2
        return 10 * np.log10(np.stack([p[:, (hz >= l) & (hz < h)].mean(1) for l, h in zip(edges, edges[1:])], 1) + 1e2)
    over = levels(x) - levels(y)
    over -= np.median(over, 0)
    out = []
    for i, row in enumerate(over):
        at = a + (i * hop + size / 2) / rate
        if (row > 9).sum() >= 3 and not any(c - 0.1 < at < c + (1.2 if n in ("e10", "m06") else 0.2) for n, c in cues):
            if out and at - out[-1][1] < 0.15:
                out[-1][1] = at
                out[-1][2] = np.maximum(out[-1][2], row)
            else:
                out.append([at, at, row])
    return [(s, e, (r[edges[:-1] < 250] > 9).sum() >= 2, " ".join(f"{int(edges[k])}:{r[k]:.0f}" for k in np.flatnonzero(r > 9)))
            for s, e, r in out]


def listed(text):
    """(name, recording second) of every sound the cue file lists."""
    period = float(re.search(r"^frame period = ([\d.]+)", text, re.M).group(1))
    cues = [(n, float(t)) for n, t in re.findall(r"^sounded = (\w+) ([\d.]+)", text, re.M)]
    for name, first, step, slots in re.findall(r"^typed = (\w+) ([\d.]+) (\d+) ([01]+)", text, re.M):
        cues += [(name, float(first) + i * int(step) * period) for i, s in enumerate(slots) if s == "1"]
    return cues


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("parts", nargs="+", choices=sorted(RATES))
    parser.add_argument("--speech", default=str(ROOT / "local/filter/speech.json"))
    parser.add_argument("--write", action="store_true")
    parser.add_argument("--report", action="store_true")
    options = parser.parse_args()
    speech = json.loads(pathlib.Path(options.speech).read_text())
    for part in options.parts:
        path = ROOT / f"data/cues/{part}.toml"
        text = path.read_text()
        loops, scripted = lines(text, "loop", 3), lines(text, "scripted", 2)
        native = decode(part, RATES[part])
        low = decode(part, LOW).astype(np.float32)
        recording = [band(low, *z) for z in BANDS]
        del low
        renders = []
        for i, loop in enumerate(loops):
            x = resampled(render(part, loop, i), RATES[part])
            renders.append([band(np.concatenate([x[-4 * LOW:], x, x[:4 * LOW]]), *z) for z in BANDS])
        by_hand = [tuple(map(float, m)) for m in re.findall(r"^keep = ([\d.]+) ([\d.]+) # by hand", text, re.M)]
        cues, wrote, seconds = listed(text), [], 0
        for start, stop in scripted:
            for run in stretches(matches(recording, loops, renders, start, stop), speech[part]["heard"]):
                a, b = run[0][0], min(run[-1][0] + 1, loops[run[0][3]][1])
                if any(x <= a and b <= y for x, y in by_hand):
                    continue  # the broadcast's own by choice, as in an ending
                b = stop if stop - b < 1.5 and stop <= loops[run[0][3]][1] else b
                others = extras(part, native, loops, render(part, loops[run[0][3]], run[0][3]), run, cues)
                clear = sum(low for _, _, low, _ in others) < OTHERS
                if clear:
                    seconds += b - a
                    wrote.append(f"music = {a:.4f} {b:.4f}\n")
                print(f"{part} {a:8.2f} to {b:8.2f} of {start:.2f} to {stop:.2f}: loop {run[0][3]}, "
                      f"match {np.median([m[1] for m in run]):.2f}, lowest {min(m[1] for m in run):.2f}, "
                      f"{1000 * np.median([m[2] for m in run]):+.0f} ms{'' if clear else ', but something else is on it'}", flush=True)
                for s, e, low, what in others if options.report else []:
                    print(f"      {s:.2f} to {e:.2f}{' low' if low else ''}  {what}")
        print(f"{part}: {len(wrote)} stretches, {seconds:.0f} s of {sum(b - a for a, b in scripted):.0f} s scripted")
        if options.write:
            rows = [l for l in text.splitlines(True) if l != NOTE and not (l.startswith("music = ") and "# by hand" not in l)]
            last = max(i for i, l in enumerate(rows) if l.startswith("scripted = ")) + 1
            path.write_text("".join(rows[:last] + [NOTE] + wrote + rows[last:]))


if __name__ == "__main__":
    main()
