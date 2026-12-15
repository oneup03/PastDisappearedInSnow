# Take runs of typing off one recording, at a time scale that sees between the hits.
#
# The text sounds come one a character, 50 ms apart, and most last about 29 ms. The one-take filter
# judges a pitch against 0.15 s either side through a 32 ms window, which a run of them fills: it
# reads the run as one held note and leaves it. Through an 8 ms window each hit stands 30 dB and
# more over the gap either side of it. So here: find the moments where a text sound's pitches rise
# out of the gaps before and after together, keep those that come in runs, and bring whatever
# stands out during each hit down to what's in the gaps: the sound's own pitches to within 2 dB of
# it, any other pitch only where it stands 6 dB over. A hit that's known to be there (a cue, from
# cue_sounds.py) comes off the same way without being looked for.
#   typing_runs.py <part> <start> <seconds> <outdir> <tag> [key=value ...]
import sys, pathlib
import numpy as np
sys.path.insert(0, str(pathlib.Path(__file__).parent))
from common import read, write

R = 32000
P = dict(n=256, hop=64, near=0.018, far=0.030, stands=12.0, second=8.0, single=18.0, lone=24.0, narrow=6.0, run=0.36,
         apart=0.03, half=0.018, over=6.0, lowest=250.0, top=9000.0, blip=0.03, tight=2.0, strong=-20.0, pad=0.004,
         edge=0.006, clear=0.004, level=1.0, tail=0.008)


def sounds_of(part):
    """The text sounds from data/cues/sounds.toml, and the other sounds as short as they are (the cursor's
    blips): name -> (seconds heard, pitches in Hz strongest first, whether it's a text sound)."""
    out = {}
    for line in pathlib.Path('data/cues/sounds.toml').read_text().splitlines():
        words = line.split('#')[0].split()
        if len(words) > 5 and words[0] in ('typing', 'sound') and words[2] == part:
            if words[0] == 'sound' and float(words[4]) > P['blip']:
                continue
            pitches = [(float(w.split(':')[0]), float(w.split(':')[1])) for w in words[5:]]
            out[words[3]] = (float(words[4]), [hz for hz, db in pitches if db >= -15.0], words[0] == 'typing')
    return out


def wides_of(part):
    """The whole of each short sound, from "pitches" lines: name -> (seconds it rings, [(Hz, dB)])."""
    out = {}
    for line in pathlib.Path('data/cues/sounds.toml').read_text().splitlines():
        words = line.split('#')[0].split()
        if len(words) > 5 and words[0] == 'pitches' and words[2] == part:
            out[words[3]] = (float(words[4]), [tuple(float(v) for v in w.split(':')) for w in words[5:]])
    return out


def after_of(sound, wide, p, rate, hop):
    """Frames after a hit's middle until its sound is over: half a hit for text, to the end of its ring for a blip."""
    half = int(round(p['half'] * rate / hop))
    if sound and sound[2]:
        return half
    ring = wide[0] if wide else sound[0] if sound else 0.0
    core = sound[0] if sound else min(ring, p['blip'])
    return max(int(np.rint((ring - core / 2 + p['pad']) * rate / hop)), half)


def sounds_pitches(part, name):
    """Every pitch listed for a sound on its "sound" or "typing" line, in Hz."""
    for line in pathlib.Path('data/cues/sounds.toml').read_text().splitlines():
        words = line.split('#')[0].split()
        if len(words) > 5 and words[0] in ('typing', 'sound') and words[2] == part and words[3] == name:
            return [float(w.split(':')[0]) for w in words[5:]]
    return []


def stft(x, n, hop, window):
    pad = np.concatenate([np.zeros(n), x, np.zeros(n)])
    frames = (len(pad) - n) // hop + 1
    idx = np.arange(n)[None, :] + hop * np.arange(frames)[:, None]
    return np.fft.rfft(pad[idx] * window, axis=1)


def running(v, lo, hi, fn):
    """fn over frames [t+lo, t+hi] of each column, by stacking shifts (edges repeat)."""
    padded = np.pad(v, ((max(-lo, 0), max(hi, 0)), (0, 0)), mode='edge')
    base = max(-lo, 0)
    return fn(np.stack([padded[base + d:base + d + len(v)] for d in range(lo, hi + 1)]), axis=0)


def find_hits(M, sounds, p=P, rate=R, wides=None, known=()):
    """Frames where a text sound's pitches stand out of the gaps either side: (frame, name, dB).
    known: [(frame, name)] that are there whatever is found; they come back with 1e9 for dB."""
    wides = wides or {}
    n, hop = p['n'], p['hop']
    near, far = int(round(p['near'] * rate / hop)), int(round(p['far'] * rate / hop))
    with np.errstate(divide='ignore'):
        L = 20 * np.log10(M + 1e-9)
    frames, bins = M.shape
    hits = []
    stands = {}   # by pitch and how long a hit's top lasts: how far it stands out of the gaps, where it's narrow

    def standing(b, top, after):
        if (b, top, after) not in stands:
            col = L[:, b:b + 1]
            shift = max(after - near, 0)   # a blip rings on: its gap after starts where the ring ends
            gaps = np.maximum(running(col, -far, -near, np.median), running(col, near + shift, far + shift, np.median))[:, 0]
            hold = running(col, -top, top, np.min)[:, 0]
            # the pitches around it: a drum or a consonant lifts them all
            around = np.median(np.stack([L[:, min(max(b + d, 0), bins - 1)] for d in (-4, -3, 3, 4)]), axis=0)
            stands[(b, top, after)] = np.where(hold - around >= p['narrow'], hold - gaps, -99.0)
        return stands[(b, top, after)]

    for name, (core, pitches, typing) in sounds.items():
        top = 2 if core > 0.02 else 1
        after = after_of(sounds[name], wides.get(name), p, rate, hop)
        rows, taken_bins = [], []
        for hz in pitches:
            b = int(round(hz * n / rate))
            if hz < p['lowest'] or b + 1 >= bins:
                continue
            if not any(abs(b - o) < 2 for o in taken_bins):   # pitches a bin apart are one pitch here
                taken_bins.append(b)
                rows.append(standing(b, top, after))
        if not rows:
            continue
        rows = np.stack(rows)
        # the main pitch, and one more with it; or the main pitch alone, further out
        s = rows[0] - (p['single'] - p['stands'])
        if len(rows) > 1:
            s = np.where(np.sort(rows[1:], axis=0)[-1] >= p['second'], rows[0], s)
        apart = int(round(p['apart'] * rate / hop))
        for t in np.flatnonzero(s >= p['stands']):
            lo, hi = max(t - apart, 0), min(t + apart + 1, frames)
            if s[t] == s[lo:hi].max() and (t == lo or s[t] > s[lo:t].max()):
                # a hit shows much the same for a few frames: its middle is the middle of those
                a, e = t, t
                while a > lo and s[a - 1] >= s[t] - p['level']:
                    a -= 1
                while e + 1 < hi and s[e + 1] >= s[t] - p['level']:
                    e += 1
                hits.append((int((a + e) // 2), name, float(s[t]), typing))
    # One hit a moment, the best fit; then only those in a run, or far enough out alone.
    hits += [(int(t), name, 1e9, False) for t, name in known]
    hits.sort(key=lambda h: -h[2])
    apart = int(round(p['apart'] * rate / hop))
    taken, kept = np.zeros(frames, bool), []
    for t, name, sc, typing in hits:
        if taken[t]:
            continue
        taken[max(t - apart, 0):t + apart + 1] = True
        kept.append((t, name, sc, typing))
    kept.sort()
    times = np.array([h[0] for h in kept])
    run = int(round(p['run'] * rate / hop))
    final = []
    scores = np.array([h[2] for h in kept])
    for t, name, sc, typing in kept:
        near = (np.abs(times - t) <= run)
        others = int((near & (times != t)).sum())
        # p['seed']: a run only counts if a hit in it stands this far out, for where there are voices
        seeded = not p.get('seed') or (len(scores) and scores[near].max() >= p['seed'])
        if (typing and others >= 2 and seeded) or sc >= p['lone']:
            final.append((t, name, sc))
    return final


def clean(X, part, p=P, report=None, rate=R, cues=()):
    """cues: [(seconds into X, sound)] known to be there: the middle of each."""
    n, hop = p['n'], p['hop']
    window = np.sqrt(0.5 - 0.5 * np.cos(2 * np.pi * np.arange(n) / n))
    S = [stft(X[:, c], n, hop, window) for c in (0, 1)]
    M = np.abs(S[0] + S[1]) / 2
    sounds, wides = sounds_of(part), wides_of(part)
    frames, bins = M.shape
    known = [(int(np.rint((at * rate + n / 2) / hop)), name) for at, name in cues if name in wides and 0 <= at * rate < len(X)]
    hits = find_hits(M, sounds, p, rate, wides, known)
    half = int(round(p['half'] * rate / hop))
    near, far = int(round(p['near'] * rate / hop)), int(round(p['far'] * rate / hop))
    gain = np.ones_like(M)
    lowest = int(np.ceil(p['lowest'] * n / rate))
    over, tight = 10 ** (p['over'] / 20), 10 ** (p['tight'] / 20)
    with np.errstate(divide='ignore'):
        L = 20 * np.log10(M + 1e-9)
    for t, name, sc in hits:
        sound, wide = (None if sc == 1e9 else sounds.get(name)), wides.get(name)
        # which pitches are the sound's own: each step it reaches, and for a strong one its neighbours
        mine = np.zeros(bins, bool)
        if wide:
            for hz, db in wide[1]:
                b, reach = int(np.rint(hz * n / rate)), 1 if db >= p['strong'] else 0
                mine[max(b - reach, 1):min(b + reach, bins - 1) + 1] = True
        elif sound:
            for hz in sounds_pitches(part, name):
                b = int(np.rint(hz * n / rate))
                mine[max(b - 1, lowest):min(b + 1, bins - 1) + 1] = True
        after = after_of(sound, wide, p, rate, hop)
        shift = max(after - near, 0)
        a, e = max(t - half, 0), min(t + after, frames - 1)
        # what each pitch holds in the gap either side: the higher of the two, so a note that starts
        # or stops under the hit keeps its edge
        at = lambda lo, hi: np.clip(np.arange(lo, hi + 1), 0, frames - 1)  # noqa: E731
        holds_db = np.maximum(np.median(L[at(t - far, t - near)], axis=0), np.median(L[at(t + near + shift, t + far + shift)], axis=0))
        holds = 10 ** (holds_db / 20)
        # its own pitches, where they stay up for as long as a hit's top lasts; and for a hit that was
        # found, any other pitch that stands well over the gaps
        top = 2 if (wide[0] if wide else sound[0]) > 0.02 else 1
        own = mine & (L[at(t - top, t + top)].min(axis=0) > holds_db + p['tight'])
        touch = own.copy()
        if sc != 1e9:
            touch[lowest:] = True   # one of its own that doesn't stay up is as any other pitch
        touch[0] = False
        most = holds * np.where(own, tight, over)
        text = sound[2] if sound else bool(wide) and wide[0] <= p['blip'] + p['pad']
        length = (wide[0] if wide else sound[0]) if text else (sound[0] if sound else min(wide[0], p['blip']))
        to_edge, tail = int(np.rint(length / 2 * rate / hop)), int(np.rint(p['tail'] * rate / hop))
        # one of its own pitches for a little longer: through the window a hit reaches past its ends
        own_a = max(min(t - to_edge - tail, a), 0)
        own_e = min(max(t + to_edge + tail, e), frames - 1) if text else e
        for u in range(own_a, own_e + 1):
            now = 10 ** (L[u] / 20)
            inside = touch if a <= u <= e else own
            g = np.where(inside & (now > most), holds / (now + 1e-12), 1.0)
            gain[u] = np.minimum(gain[u], g)
        # the click it starts with, and for a text sound the one it ends with: for a moment either side
        # of each, no pitch stays above the most it reaches in the gaps, clear of the hit
        edge, clear = int(np.rint(p['edge'] * rate / hop)), int(np.rint(p['clear'] * rate / hop))
        reach = 10 ** (np.maximum(L[at(t - far, t - near - clear)].max(axis=0), L[at(t + near + shift + clear, t + far + shift)].max(axis=0)) / 20)
        for side in ((-1, 1) if text else (-1,)):
            for u in range(t + side * to_edge - edge, t + side * to_edge + edge + 1):
                if 0 <= u < frames:
                    now = 10 ** (L[u] / 20)
                    g = np.where(now > reach, reach / (now + 1e-12), 1.0)
                    g[0] = 1.0
                    gain[u] = np.minimum(gain[u], g)
    Y = np.zeros((len(X) + 2 * n, 2))
    for c in (0, 1):
        y = np.fft.irfft(S[c] * gain, n, axis=1) * window
        for f in range(frames):
            Y[f * hop:f * hop + n, c] += y[f]
    Y = Y[n:n + len(X)] / (n / hop / 2)
    if report is not None:
        report['hits'] = [(t * hop / rate - n / rate + n / 2 / rate, name, round(sc, 1)) for t, name, sc in hits]
    return Y


if __name__ == '__main__':
    part, start, secs, outdir, tag = sys.argv[1], float(sys.argv[2]), float(sys.argv[3]), pathlib.Path(sys.argv[4]), sys.argv[5]
    p = dict(P)
    for kv in sys.argv[6:]:
        k, v = kv.split('=')
        p[k] = type(P[k])(v)
    outdir.mkdir(parents=True, exist_ok=True)
    X = read(part, start, secs)
    rep = {}
    Y = clean(X, part, p, rep)
    print(tag, len(rep['hits']), 'hits', flush=True)
    for name, a in (('before', X), ('after', Y), ('removed', X - Y)):
        write(outdir / f'{tag}_{name}.mp3', a)
