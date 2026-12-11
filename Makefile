# atma - cross-platform retro engine.
#
# Pick a backend with PLATFORM=<name>. Core (src/core) and game (game) are
# shared; each backend contributes whatever .c files sit in
# src/platform/<name>/, so dropping a new .c file there is enough to add it
# to the build. host builds natively with gcc; zxn needs the z88dk toolchain.

# GAME_DIR picks the program to build (default game; try GAME_DIR=demo).
# Game sources are the .c files at GAME_DIR's top level plus any in
# GAME_DIR/src/, so a game can grow modules by dropping files into src/
# without touching this file. Headers resolve by bare name from either
# level.
# GAME_NAME names the built artifact (default: GAME_DIR's basename, so
# GAME_DIR=../atma-scratch/fire_palette yields fire_palette.nex). Override
# it when the directory name is wrong for the SD card or for distribution,
# e.g. make GAME_DIR=demo/dvd GAME_NAME=dvdroll. NextZXOS reads long file
# names up to 255 chars, but esxDOS-era dot commands and the 8.3 scene
# tradition do not.
PLATFORM ?= host
GAME_DIR ?= game
GAME_NAME ?= $(notdir $(patsubst %/,%,$(GAME_DIR)))

# Typo guards. make silently ignores unknown variables, so a misspelled
# GAME_* assignment quietly builds the default program instead
# (GAME_IDIR=demo once built `game` and looked like a black-screen bug).
UNKNOWN_GAME_VARS := $(filter-out GAME_DIR GAME_NAME,$(filter GAME_%,$(.VARIABLES)))
ifneq ($(UNKNOWN_GAME_VARS),)
$(error Unknown variable: $(UNKNOWN_GAME_VARS). make ignores unknown variables. Did you mean GAME_DIR? GAME_DIR is currently '$(GAME_DIR)')
endif

BUILD    := build/$(PLATFORM)/$(notdir $(GAME_DIR))
CORE     := $(wildcard src/core/*.c)
PLAT     := $(wildcard src/platform/$(PLATFORM)/*.c)
# Game sources: top-level .c files plus the game's src/ subdirectory,
# so a game can grow modules without touching the engine.
GAME     := $(wildcard $(GAME_DIR)/*.c) $(wildcard $(GAME_DIR)/src/*.c)
SRCS     := $(CORE) $(PLAT) $(GAME)
# Guard: check $(strip $(GAME)) because the two wildcard calls resolve to
# a single space (not empty) when nothing matches, so a bare $(GAME) test
# misses. Stripping makes "no sources" fire the clean error, and a game
# living entirely in src/ passes.
ifeq ($(strip $(GAME)),)
$(error GAME_DIR '$(GAME_DIR)' contains no .c files. Dirs with sources: $(foreach d,$(wildcard */),$(if $(wildcard $(d)*.c),$(d))))
endif

ifeq ($(PLATFORM),host)
# Native build: run and debug the same engine the retro targets will use.
# SDL lookups are recursive (=) so they expand only when this recipe
# runs; a parse-time := would run pkg-config for every make target
# (test, docs), warning on machines without SDL and breaking `make test
# PLATFORM=zxn`.
CC      := gcc
SDL_CFLAGS = $(shell pkg-config --cflags sdl3)
SDL_LIBS = $(shell pkg-config --libs sdl3)
# CFLAGS/LIBS are recursive too: a := here would expand $(SDL_*) at parse
# time and drag the pkg-config calls back to every make run.
# The -I pair after -Iinclude lets game headers resolve by bare name from
# either the game's top level or its src/ subdirectory.
CFLAGS  = -std=c99 -Wall -Wextra -Iinclude -I$(GAME_DIR) -I$(GAME_DIR)/src -DATMA_PLATFORM_HOST $(SDL_CFLAGS)
LIBS    = $(SDL_LIBS)
TARGET  := $(BUILD)/$(GAME_NAME)
$(TARGET): $(SRCS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $^ $(LIBS) -o $@
else ifeq ($(PLATFORM),zxn)
# ZX Spectrum Next build via zcc (z88dk): SDCC backend, size-optimized,
# emitting a .nex file. The gfx backend drives the Next's hardware ports
# directly, so no sprite library joins the link; the remaining planned
# library is vt_sound, when the sound backend stops being a stub.
CC      := zcc
CFLAGS  := +zxn -vn -SO3 --opt-code-size -clib=sdcc_iy -Iinclude -I$(GAME_DIR) -I$(GAME_DIR)/src -DATMA_PLATFORM_ZXN
TARGET  := $(BUILD)/$(GAME_NAME).nex
$(TARGET): $(SRCS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $^ -startup=31 -create-app -subtype=nex -o $(BUILD)/$(GAME_NAME)
endif

# Host-side unit tests (the test gate): pure logic modules compiled and
# run natively, no SDL, no zxn. Rendering/behavior stays under the demo
# gate; this catches logic regressions in CI. `make test` locally too.
# Each test file is its own program (a main() per file, per the harness
# header), linked with the core modules it exercises. engine.c is
# excluded everywhere: it owns the run loop and drags in the platform
# seam, which no unit test under test/ needs.
TEST_BIN := build/test/run_tests
TEST_CFLAGS := -std=c99 -Wall -Wextra -Iinclude -Itests
# The test gate is host-native by definition: always gcc, never the
# PLATFORM-selected $(CC) (zcc would fail on a plain -o link).
TEST_CC := gcc
.PHONY: test
test:
	@mkdir -p build/test
	$(TEST_CC) $(TEST_CFLAGS) tests/test_strfmt.c src/core/strfmt.c \
	  -o $(TEST_BIN)_strfmt
	$(TEST_BIN)_strfmt
	$(TEST_CC) $(TEST_CFLAGS) tests/test_tilemap.c src/core/tilemap.c \
	  -o $(TEST_BIN)_tilemap
	$(TEST_BIN)_tilemap
	$(TEST_CC) $(TEST_CFLAGS) tests/test_fs.c src/platform/host/host_fs.c \
	  -o $(TEST_BIN)_fs
	$(TEST_BIN)_fs

# Emulator used by `make PLATFORM=zxn run`: EMU=mame (default; the wiki's
# recommendation and the one whose layer rendering matches the hardware) or
# EMU=zesarux. MAME runs the .nex through tools/mame_run.lua (see the file
# comment for why a plain -snapshot load breaks the tilemap backend);
# the .nex path is passed by environment variable because MAME's Lua has no
# CLI args.
MAME ?= mame
ZESARUX ?= zesarux

# Documentation pipeline. Doxygen reads the C sources and emits XML only;
# doxybook2 turns that XML into plain Markdown under docs/api; Zensical
# builds docs/ (handwritten pages plus docs/api) into one site.
# docs/api is generated, so it is gitignored and rebuilt by `make docs`.
DOCS_DIR   := docs
DOCS_API   := $(DOCS_DIR)/api
DOCS_XML   := build/doxygen/xml
DOCS_SITE  := build/docs/site
DOXYFILE   := Doxyfile
DOCS_TPL   := tools/doxybook2/templates
# doxybook2 slugifies "_" to "-" in link anchors but leaves the headings it
# emits untouched, so every function anchor would miss its heading. Keep
# underscores intact so anchors match. useFolders=false keeps every page in
# docs/api itself: doxybook2 writes links relative to the output root, which
# only resolve when the linking page sits in that same directory.
DOXYBOOK2_CONFIG := {"replaceUnderscoresInAnchors": false, "useFolders": false}
DOXYGEN    ?= doxygen
DOXYBOOK2  ?= doxybook2
ZENSICAL   ?= zensical

.PHONY: run clean docs docs-api docs-serve docs-clean
run: $(TARGET)
ifeq ($(PLATFORM),host)
	./$(TARGET)
else ifeq ($(EMU),zesarux)
	@command -v $(ZESARUX) >/dev/null 2>&1 || { \
	  echo "ZEsarUX not found as '$(ZESARUX)'. Install it, or point at the binary:"; \
	  echo "  make PLATFORM=zxn GAME_DIR=demo run EMU=zesarux ZESARUX=/path/to/zesarux"; \
	  exit 1; }
	$(ZESARUX) --noconfigfile --machine TBBlue --tbblue-fast-boot-mode --allowturbotbbluerom --snap $(TARGET)
else
	@command -v $(MAME) >/dev/null 2>&1 || { \
	  echo "MAME not found as '$(MAME)'. Install it (mame package, tbblue ROM set), or:"; \
	  echo "  make PLATFORM=zxn GAME_DIR=demo run MAME=/path/to/mame"; \
	  exit 1; }
	@test -f tools/mame_run.lua || { echo "tools/mame_run.lua missing"; exit 1; }
	# -window: the ini's `window 0` starts fullscreen. -mouseprovider none: the tbblue
	# driver has real mouse ports (IPT_MOUSE_X/Y), so with the SDL provider MAME feeds
	# the host pointer to the emulated Next and hides it; `none` leaves the cursor alone.
	# -noui_mouse: no UI cursor either (booleans are negated, they take no value).
	ATMA_NEX=$(abspath $(TARGET)) $(MAME) tbblue -window -sound none \
	  -mouseprovider none -noui_mouse \
	  -autoboot_script tools/mame_run.lua
endif
docs: docs-api
	@command -v $(ZENSICAL) >/dev/null 2>&1 || { \
	  echo "$(ZENSICAL) not found. Install it: pipx install zensical"; \
	  exit 1; }
	$(ZENSICAL) build

# Doxygen emits XML only; doxybook2 converts it to Markdown in docs/api.
# The output dir is wiped first so pages for deleted symbols do not linger.
docs-api:
	@command -v $(DOXYGEN) >/dev/null 2>&1 || { \
	  echo "$(DOXYGEN) not found. Install it: sudo zypper install doxygen"; \
	  exit 1; }
	@command -v $(DOXYBOOK2) >/dev/null 2>&1 || { \
	  echo "$(DOXYBOOK2) not found. Install it from"; \
	  echo "  https://github.com/matusnovak/doxybook2/releases"; \
	  exit 1; }
	@# Doxygen creates only the leaf of OUTPUT_DIRECTORY + XML_OUTPUT, not the
	@# parents; a fresh checkout has no build/ so create it ourselves.
	@mkdir -p $(DOCS_XML)
	$(DOXYGEN) $(DOXYFILE)
	rm -rf $(DOCS_API)
	@mkdir -p $(DOCS_API)
	$(DOXYBOOK2) --input $(DOCS_XML) --output $(DOCS_API) \
	  --templates $(DOCS_TPL) --config-data '$(DOXYBOOK2_CONFIG)'
	@# doxybook2 links files/dirs/pages with synthetic "#file-...", "#dir-..."
	@# and "#page-..." anchors that no heading in the target page defines, so
	@# drop them and let the links land on the page itself.
	find $(DOCS_API) -name '*.md' -print0 | xargs -0 sed -i -E \
	  's/(\.md)#(file|dir|page)-[^)]*/\1/g'

docs-serve: docs-api
	@command -v $(ZENSICAL) >/dev/null 2>&1 || { \
	  echo "$(ZENSICAL) not found. Install it: pipx install zensical"; \
	  exit 1; }
	$(ZENSICAL) serve

docs-clean:
	rm -rf $(DOCS_XML) $(DOCS_API) $(DOCS_SITE)

clean:
	rm -rf build
