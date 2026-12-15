# The pitches of the player's sounds, for the game's own cleaning: data/cues/sounds.toml.
# The sounds themselves are local captures from the sound chip (local/rec/fx/<part>_templates.npz);
# only what the cleaning needs is written: each sound's length and its pitches, and for the longer
# ones the game asks for in a scripted stretch (local/filter/sounds/ja_<part>.log), when each pitch
# sounds.
#   export_sounds.py   (from the repository root)
import re, sys, pathlib
import numpy as np
sys.path.insert(0, str(pathlib.Path(__file__).parent))
import one_take_filter as f
import long_sounds as l

N = f.P['n']


def hz(b):
    return b * f.R / N


R = f.R
SHORT_N, SHORT_HOP = 256, 64      # the runs stage's window: 8 ms
WIDE_FLOOR, RING_FLOOR = -36.0, -30.0
LONGEST_RUN_SOUND, LONGEST_TRACKED = 0.12, 2.5   # seconds: a sound the runs stage takes off, and one taken off by its tracks
MOST_TRACKS = 80                                 # more than this is noise or a tune: it stays on the recording
STRONG_DB, HELD = -20.0, 0.06                    # a sound of pitches holds most of its strong ones this long


def ring_of(x):
    """Seconds the sound stays within RING_FLOOR dB of its loudest 8 ms, and its strongest 8 ms spectrum in dB."""
    x = np.concatenate([np.zeros(SHORT_N), x, np.zeros(SHORT_N)])
    idx = np.arange(SHORT_N)[None, :] + SHORT_HOP * np.arange((len(x) - SHORT_N) // SHORT_HOP + 1)[:, None]
    F = np.abs(np.fft.rfft(x[idx] * np.hanning(SHORT_N), axis=1))
    level = np.sqrt((F ** 2).sum(axis=1))
    on = np.flatnonzero(level >= level.max() * 10 ** (RING_FLOOR / 20))
    best = F[level.argmax()]
    return (on[-1] - on[0]) * SHORT_HOP / R, 20 * np.log10(best / best.max() + 1e-9)


def tracks_of(x, n=1024, hop=128, zp=4, shortest=0.02):
    """A longer sound as the pitches it holds: (start s, end s, Hz, dB under its loudest)."""
    x = np.concatenate([np.zeros(n), x, np.zeros(n)])
    idx = np.arange(n)[None, :] + hop * np.arange((len(x) - n) // hop + 1)[:, None]
    F = np.abs(np.fft.rfft(x[idx] * np.hanning(n), zp * n, axis=1))
    L = 20 * np.log10(F / F.max() + 1e-9)
    live, done = [], []
    for t, row in enumerate(L):
        peaks = [i for i in range(2, len(row) - 2) if row[i] >= WIDE_FLOOR and row[i] == row[i - 2:i + 3].max()]
        used = set()
        for tr in live:
            near = [i for i in peaks if i not in used and abs(i - tr['bin']) <= zp]
            if not near:
                tr['miss'] += 1
                continue
            best = max(near, key=lambda i: row[i])
            used.add(best)
            tr.update(bin=best, last=t, miss=0)
            tr['bins'].append(best)
            tr['top'] = max(tr['top'], row[best])
        done += [tr for tr in live if tr['miss'] > 2]
        live = [tr for tr in live if tr['miss'] <= 2]
        live += [dict(bin=i, bins=[i], top=row[i], first=t, last=t, miss=0) for i in peaks if i not in used]
    out = []
    for tr in done + live:
        t0, t1 = (tr['first'] * hop - n / 2) / R, (tr['last'] * hop - n / 2) / R
        if t1 - t0 >= shortest:
            out.append((max(t0, 0.0), t1, float(np.median(tr['bins'])) * R / (zp * n), float(tr['top'])))
    return sorted(out)


def asked_for(part):
    """The sounds the game asks for with nobody playing, from a trace of the part."""
    log = pathlib.Path(f'local/filter/sounds/ja_{part}.log')
    names = set()
    if log.exists():
        for m in re.finditer(r'\[sound\] clock \d+ scene \d+ (\w)\w* (\d+)', log.read_text(errors='replace')):
            names.add(f'{m.group(1)}{int(m.group(2)):02d}')
    return names


lines = ['# The player\'s sounds, from the sound chip: how long each is heard (s), and its strongest\n',
         '# pitches in Hz with each one\'s level in dB under the strongest. Written by\n',
         '# tools/analysis/clean/export_sounds.py. "sound" lines feed the one-take filter;\n',
         '# "typing" marks the text sounds; "long" lines are sounds longer than its window.\n',
         '# "pitches" lines are for the runs stage: how long the sound rings (s), and every 125 Hz step it reaches.\n',
         '# "track" lines are a longer sound the game asks for in a scripted stretch: when each pitch\n',
         '# starts and ends (s), its Hz, and its level in dB under the sound\'s loudest.\n']
for part in ('zen', 'chu', 'kou'):
    for name, (ps, core) in f.load_sounds(part, N).items():
        kind = 'typing' if name[1:].isdigit() and 32 <= int(name[1:]) <= 48 else 'sound'
        lines.append(f'{kind} = {part} {name} {core:.8f} ' + ' '.join(f'{hz(b):g}:{db:.2f}' for b, db in ps) + '\n')
    for name, (strong, core) in l.long_sounds(part).items():
        lines.append(f'long = {part} {name} {core:.8f} ' + ' '.join(f'{hz(b):g}' for b in strong) + '\n')
    z = np.load(f'local/rec/fx/{part}_templates.npz')
    asked = asked_for(part)
    for name in z.files:
        x = z[name].astype(np.float64)
        ring, level = ring_of(x)
        if name[0] == 'e' and ring <= LONGEST_RUN_SOUND:
            steps = [(b, level[b]) for b in range(1, len(level)) if level[b] >= WIDE_FLOOR]
            lines.append(f'pitches = {part} {name} {ring:.4f} ' + ' '.join(f'{b * R / SHORT_N:g}:{db:.0f}' for b, db in steps) + '\n')
        if name in asked and LONGEST_RUN_SOUND < ring <= LONGEST_TRACKED:
            found = tracks_of(x)
            strong = [t1 - t0 for t0, t1, pitch, db in found if db >= STRONG_DB]
            held = sum(d >= HELD for d in strong) * 2 >= len(strong)   # a burst of noise has only scraps of pitch
            for t0, t1, pitch, db in found if len(found) <= MOST_TRACKS and held else []:
                lines.append(f'track = {part} {name} {t0:.3f} {t1:.3f} {pitch:.1f} {db:.1f}\n')
out = pathlib.Path('data/cues/sounds.toml')
out.write_text(''.join(lines))
print(f'wrote {out}: {len(lines) - 4} sounds')
