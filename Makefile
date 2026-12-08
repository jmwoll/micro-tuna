# micro-tuna: build a single C99 + raylib file to WebAssembly with Emscripten.
#
#   make emsdk    install a project-local Emscripten SDK into vendor/emsdk (once)
#   make raylib   fetch and build raylib for the web (once)
#   make          build build/index.html (+ .js, .wasm)
#   make serve    serve build/ on http://localhost:8000
#   make pages    copy the web build into docs/, which GitHub Pages serves from main
#   make test     run the pitch-detector self-test natively (plain cc, no raylib)
#   make native   desktop build with a synthetic demo signal (needs raylib, e.g. brew install raylib)
#   make clean    remove build output
#
# The web targets use the project-local SDK in vendor/emsdk when it exists,
# otherwise whatever emcc is on PATH. Nothing is installed globally.

EMSDK_VERSION ?= 7.0.1
EMSDK_DIR     := vendor/emsdk
# emsdk needs Python 3.10+ (macOS ships 3.9). Use the first one found; override with
# `make EMSDK_PYTHON=/path/to/python3`.
EMSDK_PYTHON  ?= $(firstword $(foreach p,python3.12 python3.13 python3.11 python3.10 python3.14 python3.15 python3,\
                   $(shell command -v $(p) 2>/dev/null)))
export EMSDK_PYTHON
# Runs a recipe line inside the local SDK's environment, if there is one.
EMENV          = $(if $(wildcard $(EMSDK_DIR)/emsdk_env.sh),. ./$(EMSDK_DIR)/emsdk_env.sh >/dev/null 2>&1 &&)

CC            := emcc
HOST_CC       ?= cc
SRC           := src/micro_tuna.c
OUT_DIR       := build
OUT           := $(OUT_DIR)/index.html
PAGES_DIR     := docs

RAYLIB_VERSION ?= 5.5
RAYLIB_DIR     ?= vendor/raylib
RAYLIB_SRC     := $(RAYLIB_DIR)/src
RAYLIB_LIB     := $(RAYLIB_SRC)/libraylib.a

# Use web/shell.html if it exists, else Emscripten's default shell.
SHELL_FILE    := $(wildcard web/shell.html)
# Optional fonts (see STYLE.md) are packed into the build if present.
ASSETS        := $(wildcard assets)

CFLAGS  := -std=c99 -Wall -Wextra -O2 -DPLATFORM_WEB -I$(RAYLIB_SRC)
LDFLAGS := $(RAYLIB_LIB) \
           -s USE_GLFW=3 \
           -s ALLOW_MEMORY_GROWTH=1 \
           -s ENVIRONMENT=web \
           $(if $(SHELL_FILE),--shell-file $(SHELL_FILE)) \
           $(if $(ASSETS),--preload-file assets)

HOST_CFLAGS := -std=c99 -Wall -Wextra -pedantic -O2

.PHONY: all emsdk raylib serve pages test native clean distclean

all: $(OUT)

$(OUT): $(SRC) $(RAYLIB_LIB) $(SHELL_FILE) | $(OUT_DIR)
	$(EMENV) $(CC) $(CFLAGS) $(SRC) -o $@ $(LDFLAGS)

emsdk:
	@test -d $(EMSDK_DIR) || git clone --depth 1 https://github.com/emscripten-core/emsdk.git $(EMSDK_DIR)
	cd $(EMSDK_DIR) && ./emsdk install $(EMSDK_VERSION) && ./emsdk activate $(EMSDK_VERSION)

$(OUT_DIR):
	mkdir -p $@

raylib: $(RAYLIB_LIB)

$(RAYLIB_LIB):
	@test -d $(RAYLIB_DIR) || git clone --depth 1 --branch $(RAYLIB_VERSION) \
		https://github.com/raysan5/raylib.git $(RAYLIB_DIR)
	$(EMENV) $(MAKE) -C $(RAYLIB_SRC) PLATFORM=PLATFORM_WEB -B

serve: $(OUT)
	python3 -m http.server 8000 --bind 127.0.0.1 --directory $(OUT_DIR)

# The published site: commit docs/ and push to update https://jmwoll.github.io/micro-tuna/
# (.nojekyll makes Pages serve the files as they are, without a Jekyll build).
pages: $(OUT)
	mkdir -p $(PAGES_DIR)
	rm -f $(PAGES_DIR)/index.*
	cp $(OUT_DIR)/index.* $(PAGES_DIR)/
	touch $(PAGES_DIR)/.nojekyll

test: | $(OUT_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -DMT_SELFTEST $(SRC) -o $(OUT_DIR)/selftest -lm
	./$(OUT_DIR)/selftest

native: $(SRC) | $(OUT_DIR)
	$(HOST_CC) $(HOST_CFLAGS) $(SRC) -o $(OUT_DIR)/micro-tuna $$(pkg-config --cflags --libs raylib) -lm

clean:
	rm -rf $(OUT_DIR)

distclean: clean
	rm -rf vendor
