# micro-tuna 🎸🐟

## About this project

<p align="center">
  <img src="docs/media/tuning.gif" width="720" alt="micro-tuna tuning a guitar: each string is plucked, the needle swings from 'tune up' or 'tune down' to 'in tune', and the string's marker turns green until all six are done">
</p>

**Tune your guitar anywhere.** micro-tuna is a guitar tuner that runs in a web page. Pluck a string: it works out which one it is and tells you which way to turn the peg.

> [!TIP]
> **Try it live: [jmwoll.github.io/micro-tuna](https://jmwoll.github.io/micro-tuna/)**
>
> Open it on your phone or laptop, allow the microphone and pluck a string. There's nothing to install and no account, and the sound is analysed on your device and never leaves it.

### Watch the intro

<p align="center">
  <a href="https://jmwoll.github.io/micro-tuna/media/micro-tuna-intro.mp4"><img src="docs/media/micro-tuna-intro-poster.jpg" width="720" alt="Play the 30-second micro-tuna intro video"></a>
</p>

A 30-second introduction with music: what the tuner shows, how it hears the right note, and where the project is going. Click the picture to play it, or [download the MP4](docs/media/micro-tuna-intro.mp4) (16 MB).

## What it does

- **Finds the string for you.** Pluck any string. micro-tuna works out which one it is and shows how many cents sharp or flat it is, on a needle that says "tune up", "tune down" or "in tune".
- **Keeps track.** Each string gets a marker once it has held in tune, so you can see at a glance which ones are done.
- **Handles more than standard tuning.** Choose Standard, Half or Whole step down, Drop D, Double drop D, Drop C, DADGAD, or Open D, G, E or C. Or switch to **chromatic** mode to tune any string to any note.
- **Shows what it hears.** A live oscilloscope and spectrum show the waveform and its harmonics. You can see, for example, when a low E's fundamental is weaker than its overtones.

Keys: `T` / `Shift+T` next or previous tuning, `C` chromatic on or off, `R` clear the tuned markers. Your tuning and mode are remembered between visits.

## Where it's going

The name comes from the longer-term goal: **micro-tuning for a song**. Standard tuning is a compromise that makes every key sound equally good, and no chord perfectly pure. micro-tuna will be able to nudge each string by a few cents to suit the chords a song actually uses, so they ring sweeter, and then tune you to those pitches. See the [roadmap](doc/roadmap.md) and the [research notes](research/guitar-tuning.md).

## Status

The tuner works. It reads pitch to within a tenth of a cent on test signals and runs in Chromium on desktop and phone-sized screens. It hasn't been tested yet on Firefox, Safari, real phones, or with a real guitar.

## Build it yourself

You need `make`, `git` and Python 3.10 or newer. Everything else is downloaded into the project folder.

```bash
make emsdk && make raylib   # once: fetch the Emscripten SDK and raylib (~1.6 GB, stays in vendor/)
make serve                  # build, then open http://localhost:8000
```

More options, including a desktop build and the pitch-detector self-test, are in [doc/building.md](doc/building.md).

## Under the hood

micro-tuna is one C99 file ([src/micro_tuna.c](src/micro_tuna.c)) that uses [raylib](https://www.raylib.com/) for graphics and is compiled to WebAssembly with [Emscripten](https://emscripten.org/). Pitch detection uses the McLeod pitch method, which doesn't jump an octave on a guitar's strong harmonics. Details:

- [How it works](doc/how-it-works.md): signal pipeline, pitch detection, microphone access
- [Building](doc/building.md): requirements, make targets, repository layout
- [Roadmap](doc/roadmap.md): what's done and what's next
- [STYLE.md](STYLE.md): the look and feel

## License

MIT. See [LICENSE](LICENSE).
