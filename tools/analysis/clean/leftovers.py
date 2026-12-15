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
#   leftovers.py <part> ... [--alone] [--write]      (from the repository root, after the game has rendered)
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
                    if not any(n == name and abs(at - t) <= APART for n, at in have)]
    path.write_text('\n'.join(out) + '\n')


if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('parts', nargs='+')
    ap.add_argument("--write", action="store_true")
    ap.add_argument("--alone", action="store_true", help="also a high pitch of a blip on its own: to look through, not to trust")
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
            got = finds(render_of(path), wides, lone=args.alone and '\nown = ' not in block)
            for t, name, db, kind in got:
                print(f'{part} loop {index} {name} at {t:8.3f} {kind} {db:5.1f} dB', flush=True)
            found[index] = [(t, name) for t, name, db, kind in got]
        if args.write:
            write_lines(part, found)
