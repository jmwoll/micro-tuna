"""For each set of chord shapes, find per-string open tuning offsets (cents vs 12-TET)
that bring the chords closest to 5-limit just intonation (least squares).

Model: note on string s = 12-TET pitch + o_s (fretted notes follow the open string).
Each chord c has a free reference r_c (where its root "wants" to be).
Target offset per chord tone: fifth +1.96, major third -13.69, minor third +15.64, root 0.
Anchor: A string = 0.
Ignores fretting sharpness (string stretch) and string inharmonicity.

The "worst interval error" is the largest gap, in cents, between any two tones of a
chord and their just-intonation targets: plain 12-TET first, then the tuned result.

Background and conclusions: research/guitar-tuning.md

Run (needs numpy):  python3 research/chord_offsets.py
"""
import numpy as np

OPEN = [40, 45, 50, 55, 59, 64]  # MIDI E2 A2 D3 G3 B3 E4
NAMES = ["E", "A", "D", "G", "B", "e"]
# interval (semitones mod 12) -> target cents offset from 12-TET (5-limit JI)
JI = {0: 0.0, 7: 701.955 - 700, 4: 386.314 - 400, 3: 315.641 - 300}

def shape(frets, root_pc):
    return frets, root_pc

def e_barre(n, minor=False):  # E-shape at fret n, root on 6th string
    return [n, n + 2, n + 2, n + (0 if minor else 1), n, n], (40 + n) % 12

def a_barre(n, minor=False):  # A-shape at fret n, root on 5th string
    return [None, n, n + 2, n + 2, n + (1 if minor else 2), n], (45 + n) % 12

C = {  # open chords: frets low E .. high e, root pitch class
    "E": ([0, 2, 2, 1, 0, 0], 4), "Em": ([0, 2, 2, 0, 0, 0], 4),
    "A": ([None, 0, 2, 2, 2, 0], 9), "Am": ([None, 0, 2, 2, 1, 0], 9),
    "D": ([None, None, 0, 2, 3, 2], 2), "Dm": ([None, None, 0, 2, 3, 1], 2),
    "G": ([3, 2, 0, 0, 0, 3], 7), "C": ([None, 3, 2, 0, 1, 0], 0),
    "F": e_barre(1), "Bm": a_barre(2, True), "F#m": e_barre(2, True),
    "C#m": a_barre(4, True), "B": a_barre(2),
}

def tones(chord):
    frets, root = chord
    out = []
    for s, f in enumerate(frets):
        if f is None:
            continue
        iv = (OPEN[s] + f - root) % 12
        out.append((s, iv))
    return out

def solve(chords, anchor=1, reg=1e-3):
    rows, rhs = [], []
    nS, nC = 6, len(chords)
    for ci, ch in enumerate(chords):
        for s, iv in tones(ch):
            row = np.zeros(nS + nC); row[s] = 1; row[nS + ci] = -1
            rows.append(row); rhs.append(JI[iv])
    for s in range(nS):  # weak pull toward 0 for strings the set never uses
        row = np.zeros(nS + nC); row[s] = reg; rows.append(row); rhs.append(0)
    row = np.zeros(nS + nC); row[anchor] = 100; rows.append(row); rhs.append(0)
    x, *_ = np.linalg.lstsq(np.array(rows), np.array(rhs), rcond=None)
    return x[:nS], x[nS:]

def worst(chords, o):
    """Per chord: worst error (cents) of any interval between two chord tones vs just."""
    res = []
    for ch in chords:
        t = tones(ch)
        errs = [o[s] - JI[iv] for s, iv in t]
        res.append(max(errs) - min(errs))  # worst pairwise interval error
    return res

def report(label, names):
    chords = [C[n] for n in names]
    o, _ = solve(chords)
    et = worst(chords, np.zeros(6)); opt = worst(chords, o)
    offs = "  ".join(f"{NAMES[i]}{o[i]:+5.1f}" for i in range(6))
    print(f"{label:<26} {offs}")
    print(f"{'':<26} worst interval error ET vs tuned: " +
          ", ".join(f"{n} {a:.0f}->{b:.0f}" for n, a, b in zip(names, et, opt)))

print("Per-chord ideal string offsets (cents, A=0):")
for n in ["E", "Em", "A", "Am", "D", "G", "C"]:
    report(n, [n])
print()
print("Per-key sets of open chords:")
report("Key of G (G C D Em)", ["G", "C", "D", "Em"])
report("Key of C (C F G Am)", ["C", "F", "G", "Am"])
report("Key of D (D G A Bm)", ["D", "G", "A", "Bm"])
report("Key of E (E A B C#m)", ["E", "A", "B", "C#m"])
report("Key of A (A D E F#m)", ["A", "D", "E", "F#m"])
report("Am / C mix (Am Dm E C G)", ["Am", "Dm", "E", "C", "G"])
print()
print("Barre-only songs (shape matters, key doesn't):")
C.update({f"E@{n}": e_barre(n) for n in range(1, 10)})
C.update({f"A@{n}": a_barre(n) for n in range(1, 10)})
report("All E-shape major barres", ["E@1", "E@3", "E@5"])
report("All A-shape major barres", ["A@2", "A@3", "A@5"])
report("Mixed E+A shapes", ["E@3", "A@3", "E@5", "A@5"])
