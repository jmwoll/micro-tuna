# Guitar tuning, temperament and "sweetened" tunings

Research notes for a possible later phase of micro-tuna (after standard tuning).
Written 2026-12-04.

## Short answer

Small per-string tuning offsets ("sweetened" tunings) are real and widely used. What
should decide them is mainly the **chord shapes** you play, especially which string
carries each chord's major or minor third. The key matters only indirectly, because it
decides which open shapes you use.

- A best compromise tuning for the usual open chords of one key barely helps. One
  string is the third in one chord and the root or fifth in the next.
- A song that keeps to one shape (say, only E-shape barre chords) can be fixed almost
  completely, in any key.

## Three separate problems

### 1. Equal temperament (math)

Frets are spaced for 12-tone equal temperament (12-TET): every semitone is 100 cents.
Compared with just (pure) intervals:

| Interval | 12-TET | Just | 12-TET error |
|---|---|---|---|
| Fifth | 700 | 702.0 | 2 cents flat (inaudible in practice) |
| Major third | 400 | 386.3 | **14 cents sharp** (audible beating) |
| Minor third | 300 | 315.6 | **16 cents flat** |

If you tune E–A–D–G as pure fourths, G–B as a pure major third and B–E as a pure
fourth, the high E ends up about 21.5 cents flat of the low E's double octave (the
syntonic comma, 81/80). No tuning makes every pair of strings pure. This is the point
of Ethan Hein's article (see Sources), which was on Hacker News in 2026.

### 2. Mechanics: fretting makes notes sharp

Pressing a string down stretches it, so fretted notes are sharper than the math says.
The effect is largest near the nut, on low frets, with high action and heavy fingers.

- Saddle intonation corrects the 12th fret only.
- Nut compensation (Buzz Feiten, compensated nuts) targets the low frets.
- A "3rd-fret G is sharp" observation most likely comes from this: a G fretted on the
  3rd fret of the low E in first position reads a few cents sharp. (Not confirmed in a
  source.)

### 3. The G–B major third in standard tuning

Only matters when tuning by ear to beat-free intervals or harmonics. A tuner set to
12-TET avoids it.

## What each chord wants

Results of [`chord_offsets.py`](chord_offsets.py): a least-squares fit of one offset per
open string, pulling each chord toward 5-limit just intonation. Fretted notes are
assumed to be exact 12-TET relative to their open string.

The ideal fix for a single open chord is to move the string that carries the third:

| Chord | The third is on | Ideal tweak (cents) |
|---|---|---|
| E | G string (G#, 1st fret) | G **−14** |
| Em | open G | G **+16** |
| A | B string (C#) | B **−14** |
| Am | B string (C) | B **+16** |
| D | high e (F#) | e **−14** |
| G | open B **and** the A string's 2nd fret | B, A **−14** |
| C | D string (E) **and** open high e | D, e **−14** |

- E and Em share root and key, yet the G string wants to move in opposite directions,
  about 30 cents apart.
- The G chord wants the A string flat, though A is the root of the A and Am chords.

### Best compromise per key

With the usual four open chords per key, the worst interval error per chord goes from
about 16 cents (plain 12-TET) to somewhere between 9 and 19 cents. In the key of G
(G C D Em) the G chord gets worse, 16 → 18. Tuning by key alone buys almost nothing.

### Best compromise per shape

| Song uses only | Fix | Result |
|---|---|---|
| E-shape barre chords | G −14 | fully fixed, any key |
| A-shape barre chords | B −14 | fully fixed, any key |
| E- and A-shapes mixed | — | back to ~15 cents error |

## What decides the tuning

1. **Which strings carry thirds** in the chords that ring longest or matter most (the
   final chord, a long open-string drone).
2. **Chord quality.** Major thirds want the string lowered, minor thirds want it
   raised; one fix can't serve both.
3. **Gain.** Distortion makes beating thirds much rougher. That is one reason for power
   chords, and reportedly why Van Halen flattened his B string a little.
4. **Key,** only indirectly, through the open shapes it leads to.

## In practice

Players use one compromise offset set and adjust thirds by feel (finger pressure,
slight bends).

- Buzz Feiten offsets: roughly −2 cents on the lower strings, +1 on B and high e.
  Published charts disagree on the details.
- The tuning attributed to James Taylor's techs: −12 cents on the low E down to −3 on
  the high e (partly "stretched octaves").
- Peterson tuners ship presets like these ("sweeteners").
- True Temperament's squiggly frets are the hardware fix.

The 2-cent fifth correction is lost in the noise of fretting pressure and string drift.
The ~14-cent third is the only adjustment that clearly pays off.

## Ideas for micro-tuna

- A per-string cents offset table, with sweetened presets.
- A "tune for this chord" mode that picks offsets from a chosen chord shape.

## Caveats

- The exact HN thread with the "3rd-fret G" claim was not confirmed.
- Published offset charts disagree. A "G −2 / B −4" set was not found in any source.
- The model ignores fretting sharpness and string inharmonicity.

## Sources

- [Ethan Hein: Why can't you tune your guitar?](https://www.ethanhein.com/wp/2019/why-cant-you-tune-your-guitar/)
- [HN discussion (mirror)](https://hn.svelte.dev/item/47254896)
- [Older HN comment on G as a fourth vs. a third](https://news.ycombinator.com/item?id=9394635)
- [Varieschi & Gower: Intonation and Compensation of Fretted String Instruments](https://arxiv.org/pdf/0906.0127)
- [Sweetwater: guitar compensation](https://www.sweetwater.com/insync/compensation-guitar/)
- [Wikipedia: Major third](https://en.wikipedia.org/wiki/Major_third)
- [Seymour Duncan forum: Buzz Feiten offsets](https://forum.seymourduncan.com/threads/tuning-and-setting-intonation-on-guitar-with-buzz-feiten-system.6295393/latest)
- [Anderson Guitar Works: tuning tips](https://www.andersonguitarworks.com/tuning-tips)
- [Peterson: Buzz Feiten preset](https://petersontuners.com/myinstrument/buzzFeiten)
- [UMGF: sweetened tunings](https://umgf.com/sweetened-tunings-t66626.html)
- [MetaFilter: why the B string is hard to tune](https://music.metafilter.com/mefi/2383)
- [Premier Guitar: You're out of tune, but that's okay](https://www.premierguitar.com/pro-advice/youre-out-of-tune-but-thats-okay)
- [jazzguitar.be: James Taylor tuning offsets](https://www.jazzguitar.be/forum/guitar-amps-gizmos/33332-james-taylor-guitar-tuning-offsets.html)
