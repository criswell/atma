/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You may obtain one at https://mozilla.org/MPL/2.0/. */

/**
 * \file main.c
 * \brief Tilemap demo: uploads 8x8 4bpp tiles, plants palette entries and
 *        composes a pattern across the map, then quits on START. Built as
 *        the hardware test for the tilemap backend.
 *
 * The composite this demo produces, given the engine's init state:
 * sprites > Layer 2 > tilemap > ULA. Two hardware facts follow, and the
 * demo works around both so the pattern actually shows:
 *
 * - Layer 2 sits ABOVE the tilemap (priority S L U T in NR 0x15) and
 *   atma_gfx_init() leaves it filled with index 0, which the palette
 *   turns into opaque black. Writing NR 0x14 (global transparency
 *   colour) to 0 makes the cleared Layer 2 see-through so the tilemap
 *   below shows.
 * - Transparent tile dots fall through the tilemap to the ULA, which
 *   after a .nex load still holds the browser's last screen. Before
 *   atma_run() the demo wipes classic bank 5 (the ULA screen) through
 *   the engine's MMU slot 1 window, so those dots show black.
 *
 * The tile definitions, palette, and map setup use only the engine API.
 * ZXN-specific display preparation is isolated in prepare_display().
 */

#include "atma/engine.h"

#if defined(ATMA_PLATFORM_ZXN)
#include <arch/zxn.h>
#include <string.h>

/* MMU slot 1 (0x2000-0x3FFF) is the engine's paging window, but before
 * atma_run() the engine has not paged anything: its cache starts
 * "unmapped", so the first atma_gfx_init() map write re-targets the
 * register and the window needs no restoring here. Classic bank 5 (the
 * ULA screen) is MMU page 10: 16K bank 5 = pages 10 and 11, bitmap plus
 * attributes live in the low 8K. */
#define ULA_SCREEN_PAGE 10
#define ULA_SCREEN      ((u8 *)0x2000)
#define ULA_SCREEN_PAGE_BYTES 8192
#endif

/* Tile ids used by the map below. */
#define T_SOLID_RED   1
#define T_SOLID_GREEN 2
#define T_CHECKER     3
#define T_SPLIT       4
#define T_GRADIENT    5
#define T_DOT         6
#define T_BOX         7
#define T_STRIPES     8

/* Tile pixels, 4bpp: eight rows of four bytes, high nibble = left
 * pixel, low nibble = right pixel. Pixel 0 is transparent. */

static const u8 tile_solid_red[ATMA_TILE_BYTES] = {
    0x11, 0x11, 0x11, 0x11,
    0x11, 0x11, 0x11, 0x11,
    0x11, 0x11, 0x11, 0x11,
    0x11, 0x11, 0x11, 0x11,
    0x11, 0x11, 0x11, 0x11,
    0x11, 0x11, 0x11, 0x11,
    0x11, 0x11, 0x11, 0x11,
    0x11, 0x11, 0x11, 0x11
};

static const u8 tile_solid_green[ATMA_TILE_BYTES] = {
    0x22, 0x22, 0x22, 0x22,
    0x22, 0x22, 0x22, 0x22,
    0x22, 0x22, 0x22, 0x22,
    0x22, 0x22, 0x22, 0x22,
    0x22, 0x22, 0x22, 0x22,
    0x22, 0x22, 0x22, 0x22,
    0x22, 0x22, 0x22, 0x22,
    0x22, 0x22, 0x22, 0x22
};

static const u8 tile_checker[ATMA_TILE_BYTES] = {
    0x12, 0x12, 0x12, 0x12,
    0x21, 0x21, 0x21, 0x21,
    0x12, 0x12, 0x12, 0x12,
    0x21, 0x21, 0x21, 0x21,
    0x12, 0x12, 0x12, 0x12,
    0x21, 0x21, 0x21, 0x21,
    0x12, 0x12, 0x12, 0x12,
    0x21, 0x21, 0x21, 0x21
};

static const u8 tile_split[ATMA_TILE_BYTES] = {
    0x11, 0x11, 0x22, 0x22,
    0x11, 0x11, 0x22, 0x22,
    0x11, 0x11, 0x22, 0x22,
    0x11, 0x11, 0x22, 0x22,
    0x11, 0x11, 0x22, 0x22,
    0x11, 0x11, 0x22, 0x22,
    0x11, 0x11, 0x22, 0x22,
    0x11, 0x11, 0x22, 0x22
};

/* Each row one shade up the palette: entries 1..8, ending on black. */
static const u8 tile_gradient[ATMA_TILE_BYTES] = {
    0x11, 0x11, 0x11, 0x11,
    0x22, 0x22, 0x22, 0x22,
    0x33, 0x33, 0x33, 0x33,
    0x44, 0x44, 0x44, 0x44,
    0x55, 0x55, 0x55, 0x55,
    0x66, 0x66, 0x66, 0x66,
    0x77, 0x77, 0x77, 0x77,
    0x88, 0x88, 0x88, 0x88
};

/* One dot, top-left pixel: the mirror and rotate bits move it around. */
static const u8 tile_dot[ATMA_TILE_BYTES] = {
    0x30, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00
};

/* Hollow box: border pixels opaque, interior transparent (shows the
 * wiped ULA, i.e. black). */
static const u8 tile_box[ATMA_TILE_BYTES] = {
    0x33, 0x33, 0x33, 0x33,
    0x30, 0x00, 0x00, 0x03,
    0x30, 0x00, 0x00, 0x03,
    0x30, 0x00, 0x00, 0x03,
    0x30, 0x00, 0x00, 0x03,
    0x30, 0x00, 0x00, 0x03,
    0x30, 0x00, 0x00, 0x03,
    0x33, 0x33, 0x33, 0x33
};

/* Horizontal stripes: even rows cyan, odd rows transparent. Adjacent
 * tiles line up into continuous stripes across a patch. */
static const u8 tile_stripes[ATMA_TILE_BYTES] = {
    0x44, 0x44, 0x44, 0x44,
    0x00, 0x00, 0x00, 0x00,
    0x44, 0x44, 0x44, 0x44,
    0x00, 0x00, 0x00, 0x00,
    0x44, 0x44, 0x44, 0x44,
    0x00, 0x00, 0x00, 0x00,
    0x44, 0x44, 0x44, 0x44,
    0x00, 0x00, 0x00, 0x00
};

/* Source rectangle for the one atma_gfx_tilemap_cells() call. */
static u16 split_entries[8 * 8];

/** \brief Quit when START is pressed. */
static void on_update(void)
{
    if (atma_input_pressed() & ATMA_BTN_START) atma_quit();
}

#if defined(ATMA_PLATFORM_ZXN)
/*
 * Prepare ZXN layers so the demo's transparent tile pixels reveal black
 * and its opaque tile pixels can be seen through the cleared Layer 2.
 * Host display behavior belongs in the host graphics backend.
 */
static void prepare_display(void)
{
    /* Before atma_run(), slot 1 is available for this one-time screen wipe.
     * The engine's first tilemap mapping will select its own page later. */
    ZXN_WRITE_REG(REG_MMU1, ULA_SCREEN_PAGE);
    memset(ULA_SCREEN, 0, ULA_SCREEN_PAGE_BYTES);

    /* Layer 2 is above the tilemap; make its cleared index-0 pixels
     * transparent so the tilemap can show through. */
    ZXN_WRITE_REG(REG_GLOBAL_TRANSPARENCY_COLOR, 0);
}
#endif

static void on_init(void)
{
    u8 i;
    u8 col;
    u8 row;
    u8 group;

    /* Layer 2 above the tilemap must go see-through: it holds the
     * engine's index-0 fill, and global transparency colour 0 makes
     * those pixels fall through to the tilemap (palette entry 0 is
     * black, which only matches NR 0x14 = 0). */
    ZXN_WRITE_REG(REG_GLOBAL_TRANSPARENCY_COLOR, 0);

    /* Palette entries for tile pixels 1..8. Entry 8 is the gradient's
     * bottom shade; the default table already has it black, this makes
     * that explicit. */
    atma_gfx_palette_set(1, 255,   0,   0);  /* red            */
    atma_gfx_palette_set(2,   0, 255,   0);  /* green          */
    atma_gfx_palette_set(3, 255, 255,   0);  /* yellow         */
    atma_gfx_palette_set(4,   0, 255, 255);  /* cyan           */
    atma_gfx_palette_set(5, 255, 255, 255);  /* white          */
    atma_gfx_palette_set(6, 255,   0, 255);  /* magenta        */
    atma_gfx_palette_set(7, 255, 128,   0);  /* orange         */
    atma_gfx_palette_set(8,   0,   0,   0);  /* black          */

    /* Palette-offset 1 re-colours the same tiles blue: the entry's
     * offset nibble adds 0x10 to every pixel lookup. */
    atma_gfx_palette_set(0x11,   0,   0, 255);  /* blue        */
    atma_gfx_palette_set(0x12,   0,  96, 255);  /* sky         */

    atma_gfx_tile_set(T_SOLID_RED, tile_solid_red);
    atma_gfx_tile_set(T_SOLID_GREEN, tile_solid_green);
    atma_gfx_tile_set(T_CHECKER, tile_checker);
    atma_gfx_tile_set(T_SPLIT, tile_split);
    atma_gfx_tile_set(T_GRADIENT, tile_gradient);
    atma_gfx_tile_set(T_DOT, tile_dot);
    atma_gfx_tile_set(T_BOX, tile_box);
    atma_gfx_tile_set(T_STRIPES, tile_stripes);

    /* Row 0: the legend, one of each tile. */
    for (i = 0; i < 8; ++i) {
        atma_gfx_tilemap_cell((i16)i, 0, (u16)(i + 1));
    }

    /* Red/green checker block, 12x8 cells (24x16 pixels of checker). */
    for (row = 3; row <= 10; ++row) {
        for (col = 1; col <= 12; ++col) {
            atma_gfx_tilemap_cell((i16)col, (i16)row, T_CHECKER);
        }
    }

    /* Split block through the cells() bulk path. */
    for (i = 0; i < 8 * 8; ++i) split_entries[i] = T_SPLIT;
    atma_gfx_tilemap_cells(15, 3, 8, 8, split_entries);

    /* Stripes block: continuity across neighbouring tiles. */
    for (row = 3; row <= 10; ++row) {
        for (col = 25; col <= 30; ++col) {
            atma_gfx_tilemap_cell((i16)col, (i16)row, T_STRIPES);
        }
    }

    /* Gradient column. */
    for (row = 13; row <= 20; ++row) {
        for (col = 2; col <= 3; ++col) {
            atma_gfx_tilemap_cell((i16)col, (i16)row, T_GRADIENT);
        }
    }

    /* The dot four ways: plain, mirror X, mirror Y, rotate. The dot
     * starts top-left; the four cells together put one dot in each
     * corner of a 2x2 block. */
    atma_gfx_tilemap_cell(6, 14, T_DOT);
    atma_gfx_tilemap_cell(7, 14, (u16)T_DOT | ATMA_TILE_MIRROR_X);
    atma_gfx_tilemap_cell(6, 15, (u16)T_DOT | ATMA_TILE_MIRROR_Y);
    atma_gfx_tilemap_cell(7, 15, (u16)T_DOT | ATMA_TILE_ROTATE);

    /* Palette-offset strip: row 18 carries offset 1 (blues), row 19 the
     * same tiles without it (red/green). Compare row to row. */
    for (group = 0; group < 4; ++group) {
        col = (u8)(12 + group * 5);
        atma_gfx_tilemap_cell((i16)col,      18, (u16)T_SOLID_RED |
                                                   ATMA_TILE_PALETTE_OFFSET(1));
        atma_gfx_tilemap_cell((i16)(col + 1), 18, (u16)T_CHECKER |
                                                   ATMA_TILE_PALETTE_OFFSET(1));
        atma_gfx_tilemap_cell((i16)(col + 2), 18, (u16)T_SPLIT |
                                                   ATMA_TILE_PALETTE_OFFSET(1));
        atma_gfx_tilemap_cell((i16)col,      19, T_SOLID_RED);
        atma_gfx_tilemap_cell((i16)(col + 1), 19, T_CHECKER);
        atma_gfx_tilemap_cell((i16)(col + 2), 19, T_SPLIT);
    }

    /* Bottom edge: split tiles full width, frame the screen. */
    for (col = 0; col < ATMA_TILEMAP_VISIBLE_W; ++col) {
        atma_gfx_tilemap_cell((i16)col, ATMA_TILEMAP_VISIBLE_H - 1, T_SPLIT);
    }
}

int main(void)
{
    /* Wipe the ULA screen (see the file comment) so transparent tile
     * dots show black instead of the browser's last frame. Runs before
     * atma_run(): the engine has not touched slot 1 yet, and its first
     * map write fixes the register afterwards. */
    ZXN_WRITE_REG(REG_MMU1, ULA_SCREEN_PAGE);
    memset(ULA_SCREEN, 0, ULA_SCREEN_PAGE_BYTES);

    /* Field order: target_fps, cpu_speed, init, update, render,
     * shutdown (see atma_config in engine.h). */
    atma_config cfg = { 60, ATMA_CPU_FASTEST, on_init, on_update, 0, 0 };
    return atma_run(&cfg);
}
