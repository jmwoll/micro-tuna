# Roadmap

## Done

- Standard tuning with automatic string detection, a cents needle and per-string "tuned" markers
- Live oscilloscope and spectrum
- Alternate tunings (Drop D, DADGAD, Open G and more) and a chromatic mode
- Layout that works on desktop and on a phone held either way

## Next

- Test on Firefox and Safari, and on real phones with a real guitar (so far: Chromium, with generated tones)
- Publish on GitHub Pages, built and deployed by GitHub Actions on every push to `main`
- Reference pitch other than 440 Hz (for example 432–446 Hz)
- Pick a string by hand, as an alternative to automatic detection
- Other instruments: bass, ukulele

## Later: tuning for a song

This is where the name comes from. Equal temperament makes every key sound equally good, and no chord perfectly pure. A guitarist can trade some of that evenness for sweeter chords in the music they actually play.

- You pick the chord shapes a song uses. The shapes matter more than the key, because they decide which string carries each chord's third.
- micro-tuna works out a small offset in cents for each string that brings those chords closer to just intonation. For example, it might lower the B string a few cents so open G-major chords ring sweeter. A song that sticks to one shape can be made almost pure; a mix of open chords gains less.
- The tuner then targets those offset pitches instead of the standard ones.
- Possible extras: saving and sharing presets, and showing how much each chord still "beats".

This needs a small model of fretted pitches (string × fret → frequency) and an optimizer over six offsets, which fits in the single C file. The groundwork is in [research/guitar-tuning.md](../research/guitar-tuning.md).
