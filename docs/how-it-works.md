# How micro-tuna works

## Tech stack

| Area | Choice |
|---|---|
| Language | C99, in **one file**: `src/micro_tuna.c` (no project headers) |
| Graphics, windowing, input | [raylib](https://www.raylib.com/) 5.5 |
| Microphone | A small Web Audio bridge inside the C file (see below) |
| Target | WebAssembly, built with [Emscripten](https://emscripten.org/) |

One file is easy to read, review and port. raylib gives drawing, fonts, input and the main loop on desktop and web alike.

The C file has three build modes:

- **web** (`emcc`): the real app, listening to the microphone.
- **native** (`cc` + raylib): plays a synthetic guitar instead of the microphone, for UI work on the desktop.
- **self-test** (`cc` with `-DMT_SELFTEST`, no raylib): runs the pitch detector on synthetic guitar signals and exits.

## Signal pipeline

```
mic ─► Web Audio (AudioWorklet) ─► ring buffer in WASM memory
    ─► mean removal, loudness gate (−55 dBFS RMS)
    ─► McLeod pitch method (MPM), 60–1200 Hz
    ─► median of the last 5 readings ─► ~50 ms smoothing
    ─► note, string, cents ─► needle and string markers
    └► oscilloscope (triggered on a rising zero crossing, for a steady picture)
    └► Hann window + 8192-point FFT ─► spectrum (log-frequency axis)
```

- **Why MPM rather than the loudest FFT bin.** Guitar strings have strong harmonics. On the low E the second harmonic is often louder than the fundamental, so picking the loudest frequency jumps an octave. MPM works in the time domain and handles this well. Its autocorrelation is computed with an FFT, so it's cheap.
- **Window.** E2 is 82.41 Hz, about 12 ms per period. A 2048-sample window at 44.1 or 48 kHz covers about 3.5 periods, which is plenty (96 kHz uses 4096). Detection runs once per frame on the newest audio.
- **Accuracy.** The self-test (`make test`) checks every semitone across the guitar's range; the worst error is under 0.1 cent.
- **Stability.** The median drops one-off jumps, such as the attack right after a pluck. The last reading stays on screen for 1.2 s after the note fades.
- **In tune.** A string counts as tuned once it stays within ±5 cents for 0.6 s. It loses the mark if it drifts past ±15 cents.

## Microphone input

raylib's audio module is built for playback and has no microphone API. So the C file uses Emscripten's `EM_JS` to:

1. call `navigator.mediaDevices.getUserMedia` with `echoCancellation`, `noiseSuppression` and `autoGainControl` turned off, since they distort the signal a tuner needs;
2. tap the stream with an `AudioWorklet` (or a `ScriptProcessorNode` on older browsers);
3. copy the samples into a ring buffer that the C code reads every frame.

Browser rules that shape the app:

- The microphone works only in a **secure context**: `https://` or `http://localhost`.
- Audio may start only after a **user gesture**, which is why the app opens on a "tap to start" screen.

The tuning and the strings/chromatic mode are saved in `localStorage`, so they survive a reload.
