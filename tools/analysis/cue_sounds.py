# The game's own sounds in the scripted stretches of a recording: "typed =" and "sounded =" lines.
#
# In a scripted stretch the game types its text and sounds its alarm and jingles on its own, so a
# run of the game with nobody playing asks for the same sounds in the same order as the recorded
# player's did. Only when differs: the recorded game was up to two seconds later into each stretch,
# and by a different amount after each wait. So each run of text is slid along the recording to where
# its sound's pitches come and go in its rhythm, the slide changing as seldom as it can; each single
# sound is then looked for near there. The game takes these off by time (src/loop_clean.c): no
# judging what's a hit under a voice, where most can't be told.
#
#   cue_sounds.py <part> ... [--write] [--report <dir>]
#
# Needs a trace of each part in Japanese, the text the recorded players had:
#   PVS_LANGUAGE=ja PVS_TRACE_SOUND=1 ... 2> local/filter/sounds/ja_<part>.log
# and data/cues/sounds.toml's "pitches" and "track" lines (clean/export_sounds.py).
import argparse, pathlib, re, sys
import numpy as np
sys.path.insert(0, str(pathlib.Path(__file__).parent / 'clean'))
from common import read, R

N, HOP = 256, 64                      # the runs stage's window, 8 ms
NEAR, FAR = 9, 15                     # frames: the gap either side of a hit, 18 to 30 ms out
LONG_N, LONG_HOP = 1024, 128          # for tracked sounds
CENTRE_WITHIN, CENTRE_SHARE = 0.010, 0.9   # a run's slide is the middle of where it shows nearly as well, this near
RUN_GAP = 0.2                         # seconds without a character: a new run, slid on its own
SHORTEST_RUN = 3                      # characters: fewer is looked for as single sounds
TEXT_SOUNDS = range(32, 49)           # the sounds text types with
SEARCH = (-1.0, 4.0)                  # seconds a run may be later in the recording than in the trace
STEP = 0.002
CHANGE = 20.0                         # what a change of slide costs, in dB summed over a run's hits
SINGLE_AROUND = (-1.5, 1.0)           # a single sound, about the slide of the text around it
SHORT_STANDS = 7.0                    # dB a single short sound must show to be listed
TRACKED_STANDS, TRACKED_OVER = 12.0, 6.0   # and a tracked one, and how far over what any moment near shows
RUN_SHOWS, RUN_WITH = 3.0, 0.012      # dB a hit a run must show; or be slid like a run that does, to within this
BLIPS = ('e01', 'e03')                # the cursor's blips: the recorded player's, and the game's own before an alarm
BLIP_STANDS, BLIP_APART = 9.0, 0.1    # dB one must show to be listed unasked, and seconds between two
STRONG_DB = -20.0
MARGIN = 3.0                          # seconds read either side of a stretch


def trace_of(part, log=None):
    """[(recording seconds, sound, clock frames)] for every sound the game asked for."""
    out = []
    for line in open(log or f'local/filter/sounds/ja_{part}.log', errors='replace'):
        m = re.match(r'\[sound\] clock (\d+) scene \d+ (\w)\w* (\d+) media ([\d.]+)', line)
        if m:
            out.append((float(m.group(4)), f'{m.group(2)}{int(m.group(3)):02d}', int(m.group(1))))
    return out


def sounds_of(part):
    """name -> (ring seconds, [(Hz, dB)], core seconds or None) from "pitches" lines, with the core its "sound"
    or "typing" line gives; and name -> [(from, to, Hz, dB)] from "track" lines."""
    wides, tracked, cores = {}, {}, {}
    for line in pathlib.Path('data/cues/sounds.toml').read_text().splitlines():
        words = line.split('#')[0].split()
        if len(words) > 4 and words[2] == part:
            if words[0] == 'pitches':
                wides[words[3]] = (float(words[4]), [tuple(float(v) for v in w.split(':')) for w in words[5:]])
            elif words[0] == 'track':
                tracked.setdefault(words[3], []).append(tuple(float(w) for w in words[4:8]))
            elif words[0] in ('sound', 'typing'):
                cores[words[3]] = float(words[4])
    return {name: wide + (cores.get(name),) for name, wide in wides.items()}, tracked


def scripted_of(part):
    out = []
    for line in pathlib.Path(f'data/cues/{part}.toml').read_text().splitlines():
        if line.startswith('scripted = '):
            a, b = line.split('=')[1].split()[:2]
            out.append((float(a), float(b)))
    return out


def running(v, lo, hi, fn):
    padded = np.pad(v, ((max(-lo, 0), max(hi, 0)), (0, 0)), mode='edge')
    base = max(-lo, 0)
    return fn(np.stack([padded[base + d:base + d + len(v)] for d in range(lo, hi + 1)]), axis=0)


def levels(x, n, hop):
    """dB by frame and bin of the mid; frame f is centred on sample f * hop - n / 2."""
    mono = np.concatenate([np.zeros(n), x.mean(axis=1), np.zeros(n)])
    idx = np.arange(n)[None, :] + hop * np.arange((len(mono) - n) // hop + 1)[:, None]
    return 20 * np.log10(np.abs(np.fft.rfft(mono[idx] * np.hanning(n), axis=1)) + 1e-9)


def frame_at(t, n, hop):
    return (t * R + n / 2) / hop


def groups_of(steps):
    """A short sound's steps as groups of neighbouring bins, from 250 Hz."""
    bins = sorted({int(round(hz * N / R)) for hz, db in steps if hz >= 250})
    out = []
    for b in bins:
        if out and b - out[-1][-1] == 1:
            out[-1].append(b)
        else:
            out.append([b])
    return out


def short_evidence(L, ring, steps, narrow=False, core=None):
    """By frame: how far the sound's pitches stand out of the gaps either side, in dB, averaged over its groups.
    narrow: and no further than each group stands over the pitches beside it, which a click or a consonant lifts too."""
    top = 2 if narrow or (core or ring) > 0.02 else 1   # frames either side that a hit's top must last
    after = max(NEAR, int(round((ring / 2 + 0.004) * R / HOP)))   # a blip rings on: its gap after starts later
    cols = sorted({b for g in groups_of(steps) for b in g})
    sub = L[:, cols]
    gaps = np.maximum(running(sub, -FAR, -NEAR, np.median), running(sub, after, after + FAR - NEAR, np.median))
    hold = running(sub, -top, top, np.min)
    E = hold - gaps
    at = {b: i for i, b in enumerate(cols)}
    out = []
    for g in groups_of(steps):
        mine = [at[b] for b in g]
        e = E[:, mine].max(axis=1)
        if narrow:
            beside = [min(max(b, 0), L.shape[1] - 1) for b in (g[0] - 4, g[0] - 3, g[-1] + 3, g[-1] + 4)]
            e = np.minimum(e, hold[:, mine].max(axis=1) - np.median(L[:, beside], axis=1))
        out.append(e)
    return np.clip(np.stack(out, axis=1), -3, 15).mean(axis=1)


def evidence_of(x, sounds, piece=20.0, lap=1.0):
    """short_evidence for each sound over the whole of x, a piece at a time to keep memory down."""
    out = {name: [] for name in sounds}
    step, extra = int(piece * R), int(lap * R)
    for a in range(0, len(x), step):
        lo, hi = max(a - extra, 0), min(a + step + extra, len(x))
        L = levels(x[lo:hi], N, HOP)
        first = (a - lo) // HOP
        count = (min(a + step, len(x)) - a) // HOP if a + step < len(x) else len(L) - first
        for name, (ring, steps, core) in sounds.items():
            out[name].append(short_evidence(L, ring, steps, name in BLIPS, core)[first:first + count])
    return {name: np.concatenate(v) for name, v in out.items()}


def tracked_evidence(LL, tracks, starts):
    """For each start (seconds into LL's audio): how far the sound's strong tracks stand over the pitches beside them."""
    bins = LL.shape[1]
    total, weight = np.zeros(len(starts)), 0
    for t0, t1, hz, db in tracks:
        c = int(round(hz * LONG_N / R))
        if db < STRONG_DB or c - 6 < 1 or c + 6 >= bins:
            continue
        beside = np.median(np.stack([LL[:, c + d] for d in (-6, -5, -4, 4, 5, 6)]), axis=0)
        over = np.clip(LL[:, c - 1:c + 2].max(axis=1) - beside, 0, 25)
        sums = np.concatenate([[0], np.cumsum(over)])
        a = np.clip(np.round(frame_at(starts + t0, LONG_N, LONG_HOP)).astype(int), 0, len(over))
        e = np.clip(np.round(frame_at(starts + t1, LONG_N, LONG_HOP)).astype(int) + 1, 0, len(over))
        total += (sums[e] - sums[a]) / np.maximum(e - a, 1) * (t1 - t0)
        weight += t1 - t0
    return total / max(weight, 1e-9)


def is_text(name):
    return name[0] == 'e' and int(name[1:]) in TEXT_SOUNDS


def runs_of(cues):
    """Runs of one text sound with no pause longer than RUN_GAP: [(sound, [cue, ...])]."""
    runs = []
    for cue in cues:
        t, name, clock = cue
        if runs and name == runs[-1][0] and t - runs[-1][1][-1][0] <= RUN_GAP:
            runs[-1][1].append(cue)
        else:
            runs.append((name, [cue]))
    return runs


def slots_of(cues):
    """A run as the game's frames between two slots, and a slot a character's time: 1 where one sounds."""
    clocks = [c[2] - cues[0][2] for c in cues]
    step = int(np.gcd.reduce(clocks[1:])) if len(clocks) > 1 else 1
    slots = ['0'] * (clocks[-1] // step + 1)
    for c in clocks:
        slots[c // step] = '1'
    return step, ''.join(slots)


def slide(runs, D, t0):
    """Each run's slide, changing as seldom as it can: [(slide, dB a hit at it, dB a hit at the run's own best)]."""
    offs = np.arange(SEARCH[0], SEARCH[1], STEP)
    S = []
    for name, cues in runs:
        s = np.zeros(len(offs))
        for t, _, _ in cues:
            i = np.round(frame_at(t + offs - t0, N, HOP)).astype(int)
            ok = (i >= 0) & (i < len(D[name]))
            s[ok] += D[name][i[ok]]
        S.append(s)
    prev, back = np.zeros(len(offs)), []
    for s in S:
        shifted = np.stack([np.roll(prev, d) for d in (-2, -1, 0, 1, 2)])
        stay, which = shifted.max(axis=0), shifted.argmax(axis=0) - 2
        jump, jump_from = prev.max() - CHANGE, int(prev.argmax())
        back.append(np.where(stay >= jump, np.arange(len(offs)) - which, jump_from) % len(offs))
        prev = np.maximum(stay, jump) + s
    j, out = int(prev.argmax()), []
    reach = int(round(CENTRE_WITHIN / STEP))
    for (name, cues), s, frm in zip(runs[::-1], S[::-1], back[::-1]):
        # the middle of where it shows nearly as well: a hit shows much the same a few ms either way
        lo, hi = max(j - reach, 0), min(j + reach + 1, len(offs))
        near = np.flatnonzero(s[lo:hi] >= s[j] - (1 - CENTRE_SHARE) * abs(s[j])) + lo
        near = set(near.tolist())
        left = right = j
        while left - 1 in near:
            left -= 1
        while right + 1 in near:
            right += 1
        mid = (left + right) // 2
        out.append((float(offs[mid]), float(s[mid] / len(cues)), float(s.max() / len(cues))))
        j = int(frm[j])
    return out[::-1]


def cue_part(part, log=None, report=None):
    """The lines for one part: (typing period, [typed lines], [sounded lines], [report rows])."""
    cues = trace_of(part, log)
    wides, tracked = sounds_of(part)
    # the recording's seconds to a frame of the game: from runs of text in the trace, which is already in recording time
    spans = [(c[-1][0] - c[0][0], c[-1][2] - c[0][2]) for _, c in runs_of([c for c in cues if c[1] in wides]) if len(c) > 8]
    period = float(np.median([s / k for s, k in spans]))
    typed, sounded, rows = [], [], []
    for A, B in scripted_of(part):
        here = [c for c in cues if A - 1.5 <= c[0] < B]
        if not here:
            continue
        t0 = A - 1.5 - MARGIN
        x = read(part, t0, B + SEARCH[1] + MARGIN - t0)
        D = evidence_of(x, {name: wides[name] for name in {c[1] for c in here} if name in wides})
        text = [(name, c) for name, c in runs_of([c for c in here if c[1] in wides and is_text(c[1])]) if len(c) >= SHORTEST_RUN]
        slides = slide(text, D, t0) if text else []
        # A run is listed if its hits show where it's slid to, or it's slid like one next to it that does:
        # then it's there, under a voice. Otherwise the recorded game wasn't typing this.
        shown = [off for (name, c), (off, at_it, own_best) in zip(text, slides) if at_it >= RUN_SHOWS]
        for (name, c), (off, at_it, own_best) in zip(text, slides):
            listed = at_it >= RUN_SHOWS or any(abs(off - o) <= RUN_WITH for o in shown)
            if listed:
                typed.append((c[0][0] + off, name) + slots_of(c))
            rows.append(f'{part} {A:9.3f} typed   {name} at {c[0][0] + off:9.3f} x{len(c):3d} slide {off:6.3f} shows {at_it:5.1f} dB'
                        f' (its own best {own_best:5.1f}){"" if listed else "  NOT LISTED"}')
        # a single sound: near the slide of the text nearest it in time
        for t, name, _ in here:
            if any(name == n and any(t == q[0] for q in c) for n, c in text) or (name not in wides and name not in tracked):
                continue
            if is_text(name):
                continue   # a character or two alone: the runs stage's to find
            near = min(zip(text, slides), key=lambda p: abs(p[0][1][0][0] - t))[1][0] if text else None
            lo, hi = (near + SINGLE_AROUND[0], near + SINGLE_AROUND[1]) if near is not None else SEARCH
            starts = np.arange(t + lo, t + hi, STEP) - t0
            if name in wides:
                i = np.round(frame_at(starts, N, HOP)).astype(int)
                ev = D[name][np.clip(i, 0, len(D[name]) - 1)]
                best = int(ev.argmax())
                found = ev[best] >= SHORT_STANDS
            else:
                a, e = max(int((starts[0] - 1.0) * R), 0), int((starts[-1] + 4.0) * R)
                ev = tracked_evidence(levels(x[a:e], LONG_N, LONG_HOP), tracked[name], starts - a / R)
                best = int(ev.argmax())
                found = ev[best] >= TRACKED_STANDS and ev[best] - np.median(ev) >= TRACKED_OVER
            if found:
                sounded.append((float(starts[best] + t0), name))
            rows.append(f'{part} {A:9.3f} sounded {name} at {starts[best] + t0:9.3f}      slide {starts[best] + t0 - t:6.3f} shows {ev[best]:5.1f} dB'
                        f' (median {np.median(ev):5.1f}){"" if found else "  NOT LISTED"}')
        # And any blip that stands clear, asked for or not: the recorded game sounds one before each alarm.
        for name in BLIPS:
            if name not in wides:
                continue
            ev = D[name] if name in D else evidence_of(x, {name: wides[name]})[name]
            reach = int(BLIP_APART * R / HOP)
            lo, hi = int(frame_at(A - t0, N, HOP)), min(int(frame_at(B - t0, N, HOP)), len(ev) - 1)
            for f in np.flatnonzero(ev[lo:hi] >= BLIP_STANDS) + lo:
                at = (f * HOP - N / 2) / R + t0
                if ev[f] == ev[max(f - reach, 0):f + reach + 1].max() and all(n != name or abs(t - at) > BLIP_APART for t, n in sounded):
                    sounded.append((float(at), name))
                    rows.append(f'{part} {A:9.3f} found   {name} at {at:9.3f}                   shows {ev[f]:5.1f} dB')
    return period, sorted(typed), sorted(sounded), rows


HEADER = '# The game\'s own sounds in the scripted stretches, by tools/analysis/cue_sounds.py: runs of text'
LINES = ('frame period = ', 'typed = ', 'sounded = ')


def write_lines(part, period, typed, sounded):
    """Replace the part's cue lines, ahead of its first loop."""
    path = pathlib.Path(f'data/cues/{part}.toml')
    kept = [line for line in path.read_text().splitlines()
            if ('# by hand' in line or not line.startswith(LINES)) and not line.startswith((HEADER[:40], '# ("typed = <sound>'))]
    new = [HEADER,
           '# ("typed = <sound> <middle of the first character> <frames a slot> <a slot a character: 1 sounds>") and single sounds ("sounded =").',
           f'frame period = {period:.7f}']
    new += [f'typed = {name} {t:.3f} {step} {slots}' for t, name, step, slots in typed]
    new += [f'sounded = {name} {t:.3f}' for t, name in sounded]
    by_hand = [line for line in kept if '# by hand' in line and line.startswith(LINES)]   # these go after the tool's own
    kept = [line for line in kept if line not in by_hand]
    new += by_hand
    at = next((i for i, line in enumerate(kept) if line.startswith('loop = ')), len(kept))
    path.write_text('\n'.join(kept[:at] + new + kept[at:]) + '\n')


if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('parts', nargs='+')
    ap.add_argument('--write', action='store_true')
    ap.add_argument('--report')
    args = ap.parse_args()
    for part in args.parts:
        period, typed, sounded, rows = cue_part(part)
        print(f'{part}: {len(typed)} runs of text, {sum(s.count("1") for _, _, _, s in typed)} characters, {len(sounded)} single sounds,'
              f' {period * 1000:.4f} ms a frame', flush=True)
        if args.report:
            pathlib.Path(args.report).mkdir(parents=True, exist_ok=True)
            pathlib.Path(args.report, f'{part}.txt').write_text('\n'.join(rows) + '\n')
        if args.write:
            write_lines(part, period, typed, sounded)
