# Building micro-tuna

## Requirements

- `make` and `git`
- Python 3.10 or newer, for the Emscripten SDK. macOS ships 3.9. The Makefile picks the first `python3.10` to `python3.15` it finds, or you can set `EMSDK_PYTHON=/path/to/python3`.

## Web build

```bash
make emsdk    # once: install the Emscripten SDK into vendor/emsdk
make raylib   # once: fetch and build raylib 5.5 for the web
make          # build build/index.html, .js and .wasm
make serve    # serve it on http://localhost:8000
```

The result in `build/` is static files that any web server can host, for example GitHub Pages. The microphone needs `https://` or `localhost`.

The Emscripten SDK lives **inside this project** (`vendor/emsdk`, about 1.6 GB, git-ignored), pinned to `EMSDK_VERSION` in the Makefile. Nothing is installed globally, and your shell's `PATH` isn't touched. To use `emcc` by hand, load the SDK into one shell:

```bash
source vendor/emsdk/emsdk_env.sh
```

`make distclean` deletes `build/` and `vendor/`.

## Without Emscripten

```bash
make test                            # pitch-detector self-test (needs only cc)
make native && ./build/micro-tuna    # desktop build with a synthetic guitar (needs raylib, e.g. brew install raylib)
```

## Optional fonts

Put two TTF files at `assets/fonts/display.ttf` and `assets/fonts/body.ttf`, and the build packs them in. Without them, raylib's built-in font is used. [STYLE.md](../STYLE.md) suggests some.

## Repository layout

```
src/micro_tuna.c   the whole app: UI, audio input, DSP, self-test
web/shell.html     the HTML page around the WebAssembly build
docs/              how it works, building, roadmap
research/          notes and a script on "sweetened" tunings
STYLE.md           look and feel
Makefile
```
