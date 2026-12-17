# What's left of the cursor's blips in the loops as rendered: "left =" lines.
#
# A loop made from several takes keeps what most of them have, pitch by pitch. A blip on one take
# can lose its low pitches that way and keep a high one that only that recording reaches, and then
# nothing in the render looks like the blip any more. So the render itself is searched for a blip
# whose pitches all stand clear; and with --alone for one of a blip's high pitches standing clear on
# its own, which a cymbal or a bell does too: that list is to look through and pick from by ear or by
# a listener's notes, not to write as it is. The game takes each off by its time (src/loop_clean.c),
# and a later search no longer finds it.
#
# Two things are told apart from music well enough to write as they are, with --tops: e03's pitch near
# 9.9 kHz, which only some recordings reach, and rows of e32's top three pitches, 50 ms apart as text
# is typed. Both were heard by a listener where the low pitches had gone, and clean loops have neither.
#
#   leftovers.py <part> ... [--tops] [--alone] [--write]      (from the repository root, after the game has rendered)
import argparse, pathlib, struct, subprocess, sys
import numpy as np
sys.path.insert(0, str(pathlib.Path(__file__).parent.parent))
sys.path.insert(0, str(pathlib.Path(__file__).parent))
import cue_sounds as cs
from common import R

N, HOP = cs.N, cs.HOP
WHOLE_STANDS = 9.0                 # dB every pitch of a blip shows, on cue_sounds' measure
ALONE_FROM, ALONE_STANDS, ALONE_NARROW = 4500.0, 15.0, 10.0   # Hz, and dB over the gaps and over the pitches beside it
APART = 0.1                        # seconds between two finds
TOP_HZ, TOP_BESIDE = 9900.0, 650.0 # e03's top pitch, and how far off to look for anything wider
TOP_STANDS, TOP_LEVEL = 18.0, 34.0 # dB over the gaps, and of itself: music and noise there reach 17 and 33
ROW_HZ = (5437.0, 7531.0, 8750.0)  # e32's top pitches
ROW_STEP, ROW_HITS = 50.05, 4      # ms a character, and how many on the beat make a row
ROW_STANDS, HIT_STANDS = 3.5, 2.5  # dB: the mean over a row and its pitches, and one hit's on two pitches


def render_of(path):
    """A render as the game saves it, at 32 kHz."""
    raw = pathlib.Path(path).read_bytes()
    magic, key, samples, rate = struct.unpack('<4sIII', raw[:16])
    x = np.frombuffer(raw[16:], np.int16).reshape(-1, 2).astype(np.float64) / 32768
    if rate != R:
        out = subprocess.run(['ffmpeg', '-loglevel', 'error', '-f', 'f64le', '-ar', str(rate), '-ac', '2', '-i', '-', '-ar', str(R),
                              '-f', 'f32le', '-'], input=x.tobytes(), capture_output=True, check=True).stdout
        x = np.frombuffer(out, np.float32).reshape(-1, 2).astype(np.float64)
    return x


def alone(L, ring, steps, core):
    """By frame: how far the best of a blip's high pitches stands out on its own, in dB, or -99."""
    after = max(cs.NEAR, int(round((ring / 2 + 0.004) * R / HOP)))
    best = np.full(len(L), -99.0)
    for g in cs.groups_of(steps):
        if g[0] * R / N < ALONE_FROM:
            continue
        sub = L[:, g]
        gaps = np.maximum(cs.running(sub, -cs.FAR, -cs.NEAR, np.median), cs.running(sub, after, after + cs.FAR - cs.NEAR, np.median))
        hold = cs.running(sub, -2, 2, np.min)
        beside = [min(max(b, 0), L.shape[1] - 1) for b in (g[0] - 4, g[0] - 3, g[-1] + 3, g[-1] + 4)]
        narrow = hold.max(axis=1) - np.median(L[:, beside], axis=1)
        best = np.maximum(best, np.where(narrow >= ALONE_NARROW, (hold - gaps).max(axis=1), -99.0))
    return best


def finds(x, wides, lone=True):
    """[(seconds in, sound, dB, 'whole' or 'alone')] for the blips left in a render."""
    out = []
    reach = int(APART * R / HOP)
    for name in cs.BLIPS:
        if name not in wides:
            continue
        ring, steps, core = wides[name]
        for a in range(0, len(x), 20 * R):   # a piece at a time, to keep memory down
            lo = max(a - R, 0)
            L = cs.levels(x[lo:a + 21 * R], N, HOP)
            first, count = (a - lo) // HOP, 20 * R // HOP
            for kind, ev, bar in (('whole', cs.short_evidence(L, ring, steps, True, core), WHOLE_STANDS),
                                  ('alone', alone(L, ring, steps, core) if lone else None, ALONE_STANDS)):
                if ev is None:
                    continue
                for f in np.flatnonzero(ev[first:first + count] >= bar) + first:
                    if ev[f] == ev[max(f - reach, 0):f + reach + 1].max():
                        out.append(((f * HOP - N / 2 + lo) / R, name, float(ev[f]), kind))
    kept = []
    for find in sorted(out, key=lambda q: -q[2]):   # one find a moment, the clearest
        if all(abs(find[0] - k[0]) > APART for k in kept):
            kept.append(find)
    return sorted(kept)


def level(x, hz):
    """dB at a pitch through an 8 ms window, for each ms."""
    step, wave = R // 1000, np.exp(-2j * np.pi * hz * np.arange(N) / R) * np.hanning(N)
    views = np.lib.stride_tricks.sliding_window_view(x, N)[::step]
    return np.concatenate([20 * np.log10(np.abs(views[a:a + 20000] @ wave) * 512 + 0.3) for a in range(0, len(views), 20000)])


def later(v, ms):
    return v[np.clip(np.arange(len(v)) + ms, 0, len(v) - 1)]


def tops(x):
    """[(seconds in, sound, dB, 'top')]: where only e03's top pitch is left."""
    x, middle = x.mean(1), N / 2 / R
    here = level(x, TOP_HZ)
    beside = np.maximum(level(x, TOP_HZ - TOP_BESIDE), level(x, TOP_HZ + TOP_BESIDE))
    hold = np.min([later(here, d) for d in (-4, 0, 4)], 0)
    gaps = np.max([later(here, d) for d in (-35, -28, -22, 60, 75, 90)], 0)  # it rings on
    stands = np.where(here >= TOP_LEVEL, np.minimum(hold - gaps, hold - beside + 3), -99)
    out = []
    while stands.max() >= TOP_STANDS:
        f = int(stands.argmax())
        out.append((f / 1000 + middle, 'e03', float(stands[f]), 'top'))
        stands[max(f - 100, 0):f + 100] = -99
    return out


def rows(x):
    """[(seconds in, sound, dB, 'row')]: each hit of the rows of e32's top pitches."""
    x, middle = x.mean(1), N / 2 / R
    stands = []
    for hz in ROW_HZ:
        v = level(x, hz)
        stands.append(np.clip(np.min([later(v, d) for d in (-4, 0, 4)], 0) - np.maximum(later(v, -25), later(v, 25)), -6, 12))
    stands = np.stack(stands, 1)
    row = np.mean([later(stands, int(round(k * ROW_STEP))) for k in range(ROW_HITS)], 0)   # over the hits, by pitch
    score = np.where((row > 1.5).sum(1) >= 2, row.mean(1), -9)
    hits = {}
    while score.max() >= ROW_STANDS:
        f = int(score.argmax())
        score[max(f - 25, 0):f + 25] = -9
        for way in (1, -1):                          # along the row from its start, both ways, over a space or two
            place, missed = float(f), 0
            while missed < 3 and 0 <= place < len(stands):
                a = max(int(round(place)) - 4, 0)
                near = np.sort(stands[a:a + 9], 1)[:, -2]    # the second best of its pitches
                best = int(near.argmax())
                if near[best] >= HIT_STANDS:
                    when = a + best
                    if all(abs(when - h) > 25 for h in hits):
                        hits[when] = float(near[best])
                    place, missed = float(when), 0
                else:
                    missed += 1
                place += way * ROW_STEP
    return [(h / 1000 + middle, 'e32', v, 'row') for h, v in hits.items()]


def write_lines(part, found):
    """Add "left =" lines under each loop: found is {loop index: [(seconds, sound), ...]}."""
    path = pathlib.Path(f'data/cues/{part}.toml')
    lines = path.read_text().splitlines()
    out, index = [], -1
    for i, line in enumerate(lines):
        out.append(line)
        if line.startswith('loop = '):
            index += 1
            have = []   # what this loop lists already
            for later in lines[i + 1:]:
                if later.startswith('loop = '):
                    break
                if later.startswith('left = '):
                    have.append((later.split()[2], float(later.split()[3])))
            out += [f'left = {name} {t:.3f}' for t, name in found.get(index, [])
                    if not any(n == name and abs(at - t) <= (0.03 if name == 'e32' else APART) for n, at in have)]
    path.write_text('\n'.join(out) + '\n')


if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('parts', nargs='+')
    ap.add_argument("--write", action="store_true")
    ap.add_argument("--alone", action="store_true", help="also a high pitch of a blip on its own: to look through, not to trust")
    ap.add_argument("--tops", action="store_true", help="also what's left of e03's and e32's top pitches")
    args = ap.parse_args()
    for part in args.parts:
        wides, _ = cs.sounds_of(part)
        blocks = pathlib.Path(f'data/cues/{part}.toml').read_text().split('\nloop = ')[1:]
        found = {}
        for index, block in enumerate(blocks):
            path = pathlib.Path(f'audio/loops/{part}_{index}.pcm')
            if not path.exists():
                continue
            # birdsong has trills of its own up there: only a whole blip counts in it
            render = render_of(path)
            got = finds(render, wides, lone=args.alone and '\nown = ' not in block)
            if args.tops and '\nown = ' not in block:
                got = sorted(got + [q for q in tops(render) + rows(render) if not any(abs(q[0] - g[0]) < 0.03 for g in got)])
            for t, name, db, kind in got:
                print(f'{part} loop {index} {name} at {t:8.3f} {kind} {db:5.1f} dB', flush=True)
            # (with "own =" lines it's birdsong, and what passes for a blip there is a bird)
            found[index] = [] if '\nown = ' in block else [(t, name) for t, name, db, kind in got]
        if args.write:
            write_lines(part, found)
