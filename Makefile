# micro-tuna: build a single C99 + raylib file to WebAssembly with Emscripten.
#
#   make raylib   fetch and build raylib for the web (once)
#   make          build build/index.html (+ .js, .wasm)
#   make serve    serve build/ on http://localhost:8000
#   make clean    remove build output
#
# Requires emcc on PATH (source emsdk_env.sh first).

CC            := emcc
SRC           := src/micro_tuna.c
OUT_DIR       := build
OUT           := $(OUT_DIR)/index.html

RAYLIB_VERSION ?= 5.5
RAYLIB_DIR     ?= vendor/raylib
RAYLIB_SRC     := $(RAYLIB_DIR)/src
RAYLIB_LIB     := $(RAYLIB_SRC)/libraylib.web.a

# Use web/shell.html if it exists, else Emscripten's default shell.
SHELL_FILE    := $(wildcard web/shell.html)

CFLAGS  := -std=c99 -Wall -Wextra -O2 -DPLATFORM_WEB -I$(RAYLIB_SRC)
LDFLAGS := $(RAYLIB_LIB) \
           -s USE_GLFW=3 \
           -s ALLOW_MEMORY_GROWTH=1 \
           -s ENVIRONMENT=web \
           $(if $(SHELL_FILE),--shell-file $(SHELL_FILE))

.PHONY: all raylib serve clean distclean

all: $(OUT)

$(OUT): $(SRC) $(RAYLIB_LIB) $(SHELL_FILE) | $(OUT_DIR)
	$(CC) $(CFLAGS) $(SRC) -o $@ $(LDFLAGS)

$(OUT_DIR):
	mkdir -p $@

raylib: $(RAYLIB_LIB)

$(RAYLIB_LIB):
	@test -d $(RAYLIB_DIR) || git clone --depth 1 --branch $(RAYLIB_VERSION) \
		https://github.com/raysan5/raylib.git $(RAYLIB_DIR)
	$(MAKE) -C $(RAYLIB_SRC) PLATFORM=PLATFORM_WEB -B

serve: $(OUT)
	python3 -m http.server 8000 --directory $(OUT_DIR)

clean:
	rm -rf $(OUT_DIR)

distclean: clean
	rm -rf vendor
