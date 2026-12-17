# What the game's own sounds, as listed in data/cues/<part>.toml, still show in the scripted
# stretches as the game renders them, against what they show on the recording. The measure is
# cue_sounds.py's, the one that found them: how far a sound's pitches stand out of the gaps beside
# them at the moment it's listed for, where under 2 dB is what any moment shows.
#   audit_cues.py [<part> ...]        (from the repository root, after the game has rendered)
import math, pathlib, sys
import numpy as np
sys.path.insert(0, str(pathlib.Path(__file__).parent.parent))
sys.path.insert(0, str(pathlib.Path(__file__).parent))
import cue_sounds as cs
from audit_renders import load
from common import read, R

PIECE = 30.0       # seconds at most in a piece: kFilteredPiece in src/audio_cues.c
SHOWS = 4.0        # dB: a typed character that still shows


def pieces_of(part):
    """The game's pieces in the order it numbers them: [(index, from, to, scripted)]."""
    out = []
    for line in pathlib.Path(f'data/cues/{part}.toml').read_text().splitlines():
        if line.startswith(('filter = ', 'scripted = ')):
            a, b = (float(w) for w in line.split('=')[1].split('#')[0].split()[:2])
            count = math.ceil((b - a) / PIECE - 1e-9)
            for i in range(count):
                out.append((len(out), a + (b - a) * i / count, b if i + 1 == count else a + (b - a) * (i + 1) / count,
                            line.startswith('scripted')))
    return out


def cues_of(part):
    """[(recording seconds, sound)] from the part's "typed =" and "sounded =" lines."""
    period, out = 0.0, []
    for line in pathlib.Path(f'data/cues/{part}.toml').read_text().splitlines():
        words = line.split()
        if line.startswith('frame period = '):
            period = float(words[3])
        elif line.startswith('typed = '):
            out += [(float(words[3]) + i * int(words[4]) * period, words[2]) for i, c in enumerate(words[5]) if c == '1']
        elif line.startswith('sounded = '):
            out.append((float(words[3]), words[2]))
    return out


def shown(x, t0, cues, wides, tracked):
    """What each cue shows in x, which starts at recording second t0: [(sound, dB)]."""
    out = []
    names = {name for _, name in cues if name in wides}
    D = cs.evidence_of(x, {name: wides[name] for name in names}) if names else {}
    for at, name in cues:
        if name in wides:
            f = int(round(cs.frame_at(at - t0, cs.N, cs.HOP)))
            if 0 <= f < len(D[name]):
                out.append((name, float(D[name][max(f - 2, 0):f + 3].max())))
        elif name in tracked:
            a, e = max(int((at - t0 - 1.0) * R), 0), int((at - t0 + 4.0) * R)
            ev = cs.tracked_evidence(cs.levels(x[a:e], cs.LONG_N, cs.LONG_HOP), tracked[name], np.array([at - t0 - a / R]))
            out.append((name, float(ev[0])))
    return out


def main():
    for part in [a for a in sys.argv[1:]] or ['zen', 'chu', 'kou']:
        wides, tracked = cs.sounds_of(part)
        cues = cues_of(part)
        before, after, missing = [], [], 0
        for index, a, b, scripted in pieces_of(part):
            here = [c for c in cues if a + 0.1 <= c[0] < b - 0.1]
            if not scripted or not here:
                continue
            path = pathlib.Path(f'audio/loops/{part}_f{index}.pcm')
            rendered = load(path) if path.exists() else None
            raw = read(part, a, b - a)
            if rendered is None:
                missing += len(here)   # not rendered, or as recorded: nothing came off
                rendered = raw
            before += shown(raw, a, here, wides, tracked)
            after += shown(rendered, a, here, wides, tracked)
        text = lambda rows: [db for name, db in rows if cs.is_text(name)]  # noqa: E731
        print(f'{part}: {len(text(before))} typed characters listed: {sum(db >= SHOWS for db in text(before))} show on the recording,'
              f' {sum(db >= SHOWS for db in text(after))} in the renders (mean {np.mean(text(before)):.1f} dB to {np.mean(text(after)):.1f})')
        for name in sorted({name for name, _ in before if not cs.is_text(name)}):
            was, now = [db for n, db in before if n == name], [db for n, db in after if n == name]
            print(f'  {name}: {len(was)} listed, mean {np.mean(was):.1f} dB on the recording, {np.mean(now):.1f} in the renders'
                  f' (most left: {max(now):.1f})')
        if missing:
            print(f'  {missing} cues are in pieces with no render')


if __name__ == '__main__':
    main()
