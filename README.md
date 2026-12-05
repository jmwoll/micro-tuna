# micro-tuna 🎸🐟

A small, dark-themed guitar tuner that runs in the browser.

micro-tuna listens to your guitar through the microphone and shows you, in real time:

- the **detected pitch**: the closest note, its frequency in Hz, and how far off you are in cents
- an **oscilloscope** view of the incoming waveform
- a **spectrum** view of the frequencies it hears

The first goal is plain: open the page, allow the microphone, tune to **standard tuning (E A D G B E)**, and you're done.

It also does two things beyond that:

- **Tunings.** Pick a tuning from the list at the top: Standard, Half step down, Whole step down, Drop D, Double drop D, Drop C, DADGAD, Open D, Open G, Open E or Open C. The string medallions, the spectrum guides and the target notes follow the tuning.
- **Chromatic mode.** In `strings` mode (the default) the needle measures against the nearest string of the chosen tuning. In `chromatic` mode it measures against the nearest semitone, sharps and flats included (shown as e.g. `F#2 (= Gb2)`), so you can tune any string to any note. The display stays the same; a string medallion still lights up and gets marked as tuned when the note is that string's own note.

Keys: `T` / `Shift+T` next / previous tuning, `C` chromatic on/off, `R` reset the tuned markers. The web build remembers the tuning and the mode between visits (`localStorage`).

> **Status:** first implementation of Phase 1. The pitch detector passes its self-test (`make test`). The web build has not been tested in a browser yet.
>
> The look is described in [STYLE.md](STYLE.md).

---

## Tech stack and constraints

| Area | Choice |
|---|---|
| Language | **C99** |
| Source layout | **One C file** (`src/micro_tuna.c`). No project headers; system and raylib headers only |
| Graphics / windowing / input | **[raylib](https://www.raylib.com/)** |
| Audio | raylib's audio module where it covers the need (see [Microphone input](#microphone-input) below) |
| Target | **WebAssembly** built with **[Emscripten](https://emscripten.org/)** (`emcc`) |
| Look | Dark theme throughout |

We keep it this small on purpose. One file is easy to read, review and port. raylib gives us drawing, fonts, input and the main loop on desktop and web alike.

---

## Phase 1: standard tuning (MVP)

This is the only scope for now.

### User flow

1. The user opens the page and sees a dark screen with a **"Click / tap to start"** prompt.
   Browsers allow audio only after a user gesture, and they ask for microphone permission at that point.
2. The browser asks for microphone access, and the user allows it.
3. The user plucks a string. The tuner:
   - detects the pitch,
   - works out which of the six strings it is closest to (auto mode),
   - shows how many cents sharp or flat the string is, with a needle or bar and a color (red, yellow, green).
4. When the string is within ±5 cents and holds steady, the string shows as **in tune** ✅.
5. The user repeats this for all six strings. A small row of six string indicators shows which strings are done.

### Target pitches (A4 = 440 Hz, 12-TET)

| String | Note | Frequency |
|---|---|---|
| 6 (thickest) | E2 | 82.41 Hz |
| 5 | A2 | 110.00 Hz |
| 4 | D3 | 146.83 Hz |
| 3 | G3 | 196.00 Hz |
| 2 | B3 | 246.94 Hz |
| 1 (thinnest) | E4 | 329.63 Hz |

The general formula is `f = 440 · 2^((n − 69) / 12)`, where `n` is the MIDI note number. The offset in cents is `1200 · log2(f_measured / f_target)`.

### Screen layout (sketch)

```
┌──────────────────────────────────────────────────────────┐
│  micro-tuna                                  A4 = 440 Hz │
├──────────────────────────────────────────────────────────┤
│                                                          │
│                         A2                               │
│                     110.3 Hz                             │
│        ─────────────────┼──────▲──────────────           │
│        -50             0     +5 cents       +50          │
│                                                          │
│     [E2 ✓]  [A2 ●]  [D3 ·]  [G3 ·]  [B3 ·]  [E4 ·]       │
├───────────────────────────┬──────────────────────────────┤
│ oscilloscope              │ spectrum (log frequency)     │
│ ~~~~/\/\/\~~~~/\/\/\~~~~  │  ▁▁▂▇▂▁▁▃▁▁▂▁▁▁▁              │
└───────────────────────────┴──────────────────────────────┘
```

- **Dark, warm palette:** near-black brown background, brass and ember accents, and muted rust, amber and sage for the tuning state. See [STYLE.md](STYLE.md).
- **Responsive:** the canvas fills the browser window and reflows for phone portrait as well as desktop landscape.

### Signal pipeline

```
mic ─► capture buffer (float32, mono, 44.1/48 kHz)
     ─► ring buffer (~4096 samples)
     ─► DC removal + light high-pass (~60 Hz)
     ─► signal gate (ignore when RMS is below a threshold)
     ─► pitch detection (YIN or McLeod/MPM)
     ─► median + exponential smoothing
     ─► note / string / cents ─► UI
     └► same buffer ─► oscilloscope (zero-crossing trigger for a stable picture)
     └► Hann window + FFT ─► magnitude spectrum (dB, log-frequency axis)
```

Notes on the choices:

- **Pitch detection.** We use the **McLeod pitch method (MPM)**, a time-domain method, not "the highest FFT bin". Guitar strings have strong harmonics, and the low E's fundamental is often weaker than its second harmonic, which would make FFT-peak picking jump an octave. YIN and MPM both handle this well and are short enough to write in plain C.
- **Window size.** The low E2 is 82.41 Hz, about 12 ms per period. MPM works with about two periods, so a **2048-sample** window at 44.1/48 kHz (~43 ms, 3.5 periods) is enough; 96 kHz uses 4096. Detection runs once per frame on the newest window. The autocorrelation is computed with an FFT, so this is cheap.
- **Accuracy target.** ±1 cent on a steady note. A good tuner reads well within that, and ±5 cents counts as "in tune" in the UI.
- **FFT.** A small iterative radix-2 FFT inside the single file. It is used only for the spectrum display, not for the pitch itself.
- **Stability.** A median over the last five readings removes one-off jumps, such as during the attack right after a pluck. The last good reading is held for about a second after the note decays.

### Microphone input

raylib's audio module (`raudio`, built on miniaudio) is made for **playback**. It has no public API for recording from a microphone. We chose option 1 of these two:

1. **Small JavaScript bridge inside the C file (implemented).** Use Emscripten's `EM_JS` / `EM_ASYNC_JS` to call `navigator.mediaDevices.getUserMedia`, run the stream through an `AudioWorklet` (or a `ScriptProcessorNode` as a fallback), and copy the samples into a ring buffer in WASM memory that the C code reads every frame. This stays in one file and gives full control over the browser side.
2. **miniaudio capture device.** miniaudio supports capture through Web Audio. Reaching it through raylib's build needs care, because raylib does not expose a capture device.

raylib still handles everything else: window, drawing, fonts, input and the main loop through `emscripten_set_main_loop`.

Browser requirements:

- `getUserMedia` works only in a **secure context**: `https://` or `http://localhost`.
- The audio context must start from a **user gesture**, which is why the app starts on a click/tap screen.
- Turn off the browser's `echoCancellation`, `noiseSuppression` and `autoGainControl`. They distort the signal a tuner needs.

### Definition of done for Phase 1

- [ ] Page loads on current Chrome, Firefox and Safari (desktop and mobile)
- [ ] Click/tap-to-start, then the microphone permission prompt
- [ ] Stable pitch readout for all six open strings of a guitar in standard tuning
- [ ] Auto string detection with a cents needle and an in-tune indicator
- [ ] Live oscilloscope and spectrum views
- [ ] Dark theme, usable on a phone held in portrait
- [ ] Builds with a single `make` command to static files that can be hosted anywhere (e.g. GitHub Pages)

---

## Later phases (not in scope yet)

These are ideas for after Phase 1 works well. They are listed so the Phase 1 design doesn't block them.

### Phase 2: more tunings and settings

- Reference pitch other than 440 Hz (for example 432–446 Hz)
- ~~Alternate tunings: Drop D, DADGAD, Open G, half-step down, and so on~~ (done, plus a chromatic mode)
- Manual string selection, as an alternative to auto detection
- Other instruments (bass, ukulele)

### Phase 3: micro-tuning for a song

The longer-term idea, and where the name comes from: tune the guitar **beyond equal temperament**, to fit a specific piece of music.

- The user picks a **key/scale** (for example G major) and, optionally, the **chord shapes** a song uses.
- micro-tuna computes a **per-string offset in cents** that makes those chords and intervals sound purer, closer to just intonation, at the cost of other keys. Two examples: lowering the B string a few cents so G-major shapes sound sweeter, or tempering the thirds of the chords that matter most.
- The tuner then targets these offset pitches instead of the 12-TET ones.
- Possible extras: saving and sharing tuning presets, and showing how much each chord shape "beats" with the chosen offsets.

This needs a small model of fretted pitches (string × fret → frequency) and an optimizer over a handful of offsets. That fits a single C file well.

---

## Building

Requirements:

- `make` and `git`
- Python 3.10 or newer for the Emscripten SDK. macOS ships 3.9; the Makefile picks the first `python3.10`–`python3.15` it finds, or you can set `EMSDK_PYTHON=/path/to/python3`.

The Emscripten SDK is installed **inside this project** (`vendor/emsdk`, about 1.6 GB, git-ignored). It is pinned to the version in the Makefile (`EMSDK_VERSION`, currently 7.0.1). Nothing is installed globally, your shell's `PATH` is not touched, and other projects keep their own Emscripten. The Makefile loads the SDK's environment only for its own commands.

```bash
# 1. Install the project-local Emscripten SDK (once)
make emsdk

# 2. Fetch and build raylib 5.5 for the web (once)
make raylib

# 3. Build micro-tuna to build/index.html + .js + .wasm
make

# 4. Serve it locally (the microphone needs localhost or https)
make serve        # then open http://localhost:8000
```

To use `emcc` by hand in a terminal, load the local SDK into that shell only:

```bash
source vendor/emsdk/emsdk_env.sh
```

To remove everything that was downloaded, run `make distclean`. It deletes `build/` and `vendor/`.

Two more targets work without Emscripten:

```bash
# Pitch-detector self-test on synthetic guitar signals (only needs cc)
make test
```

```bash
# Desktop build that plays a synthetic guitar instead of the microphone (needs raylib, e.g. brew install raylib)
make native && ./build/micro-tuna
```

Optional fonts: put two TTF files at `assets/fonts/display.ttf` and `assets/fonts/body.ttf` (see [STYLE.md](STYLE.md) for suggestions). The build packs them in automatically. Without them, raylib's built-in font is used.

## Repository layout

```
micro-tuna/
├── src/
│   └── micro_tuna.c     # the whole app: UI, audio input, DSP, self-test
├── web/
│   └── shell.html       # minimal dark HTML shell for the Emscripten output
├── assets/fonts/        # optional TTF fonts (not included yet)
├── vendor/              # raylib checkout, fetched by `make raylib` (git-ignored)
├── build/               # build output (git-ignored)
├── Makefile
├── STYLE.md             # look and feel
├── LICENSE
└── README.md
```

Later: a GitHub Actions workflow that builds the WASM and deploys `build/` to GitHub Pages on every push to `main`.

## License

MIT. See [LICENSE](LICENSE).
