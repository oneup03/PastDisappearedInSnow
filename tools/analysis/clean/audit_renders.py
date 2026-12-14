# What's left of the player's typing and blips in the game's renders, or in any audio: the runs
# stage's own test, at the bar the game uses and at a lower one that also shows what's near it.
# In clean music and under a voice it finds nothing at the game's bar, and next to nothing lower.
#   audit_renders.py [<part> ...]            every audio/loops/<part>_*.pcm
#   audit_renders.py <part> <file> [...]     those files (a render, or anything ffmpeg reads)
# Times are seconds into each file.
import sys, pathlib, struct, subprocess
import numpy as np
sys.path.insert(0, str(pathlib.Path(__file__).parent))
import typing_runs as tr

R = tr.R
LOWER = dict(stands=8.0, second=5.0, single=14.0, lone=20.0)


def load(path):
    raw = pathlib.Path(path).read_bytes()
    if raw[:4] == b'PVSL':
        _, _, samples, rate = struct.unpack('<4sIII', raw[:16])
        if samples == 0:
            return None   # the cleaning found nothing: the recording plays as it is
        if rate == R:
            return np.frombuffer(raw[16:], np.int16).reshape(-1, 2).astype(np.float64) / 32768
        cmd = ['ffmpeg', '-loglevel', 'error', '-f', 's16le', '-ar', str(rate), '-ac', '2', '-i', '-']
        raw = raw[16:]
    else:
        cmd, raw = ['ffmpeg', '-loglevel', 'error', '-i', str(path)], None
    out = subprocess.run(cmd + ['-ar', str(R), '-ac', '2', '-f', 'f32le', '-'], input=raw, capture_output=True, check=True).stdout
    return np.frombuffer(out, np.float32).reshape(-1, 2).astype(np.float64)


def hits(X, part, p):
    """(seconds, name, dB) over the whole of X, a minute at a time."""
    n, hop = p['n'], p['hop']
    window = np.sqrt(0.5 - 0.5 * np.cos(2 * np.pi * np.arange(n) / n))
    sounds = tr.sounds_of(part)
    out = []
    for a in range(0, len(X), 60 * R):
        lo, hi = max(a - R, 0), min(a + 61 * R, len(X))
        M = np.abs(tr.stft(X[lo:hi, 0], n, hop, window) + tr.stft(X[lo:hi, 1], n, hop, window)) / 2
        for t, name, score in tr.find_hits(M, sounds, p, R):
            at = lo / R + (t * hop - n / 2) / R
            if a / R <= at < a / R + 60:
                out.append((at, name, score))
    return out


def seconds(found):
    """"12 15-17 40": the seconds with anything in them."""
    secs = sorted({int(t) for t, _, _ in found})
    out, i = [], 0
    while i < len(secs):
        j = i
        while j + 1 < len(secs) and secs[j + 1] == secs[j] + 1:
            j += 1
        out.append(str(secs[i]) if i == j else f'{secs[i]}-{secs[j]}')
        i = j + 1
    return ' '.join(out)


def main():
    args = sys.argv[1:]
    files = [a for a in args if a not in ('zen', 'chu', 'kou')]
    parts = [a for a in args if a in ('zen', 'chu', 'kou')] or ['zen', 'chu', 'kou']
    if files:
        jobs = [(parts[0], pathlib.Path(f)) for f in files]
    else:
        key = lambda p: (p.stem.split('_')[1][0] == 'f', int(p.stem.split('_')[1].lstrip('f')))  # noqa: E731
        jobs = [(part, f) for part in parts for f in sorted(pathlib.Path('audio/loops').glob(f'{part}_*.pcm'), key=key)]
    total = [0, 0, 0.0]
    for part, path in jobs:
        X = load(path)
        if X is None:
            continue
        sure = hits(X, part, dict(tr.P))
        near = hits(X, part, dict(tr.P, **LOWER))
        total[0] += len(sure); total[1] += len(near); total[2] += len(X) / R
        if near:
            print(f'{path.name} ({len(X) / R:.0f} s): {len(sure)} at the game\'s bar, {len(near)} at the lower one: {seconds(near)}', flush=True)
        else:
            print(f'{path.name} ({len(X) / R:.0f} s): clean', flush=True)
    print(f'in all: {total[0]} at the game\'s bar, {total[1]} at the lower one, in {total[2] / 60:.1f} min')


if __name__ == '__main__':
    main()
