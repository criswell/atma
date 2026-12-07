/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

/**
 * \file main.c
 * \brief Big-tilemap world demo: attaches a world (smaller than the
 *        engine's ceiling, sized like a game's would be), scrolls the
 *        camera around it with the direction buttons and quits on
 *        START. Built as the hardware test for the world streaming
 *        (atma_gfx_tilemap_world_*); the classic 40x32 API has its own
 *        demo (demo/tilemap).
 *
 * The world is generated, not art: 16-row bands of distinct tiles so
 * any mis-streamed cell is an obvious wrong colour, and every 16th
 * column carries a palette offset so streaming proves the attribute
 * byte rides along with the tile number. Scroll around the world edges
 * and watch for (a) wrong tiles at the leading edge, (b) attribute
 * columns drifting out of alignment, (c) garbage anywhere. FIRE1
 * stamps a direct-write overlay at the window center, showing the
 * classic cell API composing over a live world (it scrolls away with
 * the next camera move, repaint as policy C overwrites it).
 *
 * The whole demo uses only the engine API: no platform conditionals,
 * no runtime files.
 */

#include "atma/engine.h"

/* World size: deliberately not the header's old defaults - a game's
 * world, sized in cells. 128x64 cells is 16K of entries, one bank. */
#define WORLD_W 128
#define WORLD_H 64

/* Tile ids. 0 stays the blank/transparent tile. */
#define T_SOLID_RED   1
#define T_SOLID_GREEN 2
#define T_CHECKER     3
#define T_SPLIT       4
#define T_GRADIENT    5
#define T_BOX         6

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

/* Each row one shade up the palette: a direction cue while scrolling. */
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

/* Hollow box: border pixels opaque, interior transparent. Chain a run
 * of them and the joins show any half-cell streaming slip. */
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

/** The world: WORLD_W x WORLD_H cells, u16 entries, static like a game. */
static u16 world[WORLD_W * WORLD_H];

/** Camera position, world cells. */
static u8 cam_x, cam_y;

/**
 * \brief Fill the world: 16-row bands of one tile each, cycling through
 *        the tile ids; every 16th column carries palette offset 1.
 *
 * The band edges (wrong tile streaming vertically) and the offset
 * columns (attribute-byte drift) are the two failure surfaces this
 * design makes visible at a glance.
 */
static void world_build(void)
{
    u16 col, row;
    u16 tile;
    /* The ids as data: SDCC's constant propagation chokes on a u16
     * array indexed by a computed value in this context (ICE at
     * SDCCgenconstprop), so the band pick walks a byte table. */
    static const u8 band_tiles[] = {
        T_CHECKER, T_SOLID_RED, T_GRADIENT, T_SOLID_GREEN,
        T_SPLIT, T_BOX
    };
    const u8 n_bands = (u8)(sizeof band_tiles / sizeof band_tiles[0]);

    for (row = 0; row < WORLD_H; ++row) {
        tile = band_tiles[(row / 16) % n_bands];
        for (col = 0; col < WORLD_W; ++col) {
            u16 entry = tile;
            if ((col & 15) == 0) {
                entry |= (u16)(ATMA_TILE_PALETTE_OFFSET(1)
                               | ATMA_TILE_MIRROR_Y);
            }
            world[(u32)row * WORLD_W + col] = entry;
        }
    }
}

/** \brief Quit on START; move the camera with the directions. */
static void on_update(void)
{
    u16 buttons = atma_input_down();

    if (buttons & ATMA_BTN_LEFT) {
        if (cam_x) --cam_x;
    } else if (buttons & ATMA_BTN_RIGHT) {
        if (cam_x < WORLD_W - ATMA_TILEMAP_VISIBLE_W) ++cam_x;
    }
    if (buttons & ATMA_BTN_UP) {
        if (cam_y) --cam_y;
    } else if (buttons & ATMA_BTN_DOWN) {
        if (cam_y < WORLD_H - ATMA_TILEMAP_VISIBLE_H) ++cam_y;
    }

    atma_gfx_tilemap_world_scroll(cam_x, cam_y);

    if (atma_input_pressed() & ATMA_BTN_FIRE1) {
        atma_gfx_tilemap_cell(ATMA_TILEMAP_VISIBLE_W / 2 - 1,
                              ATMA_TILEMAP_VISIBLE_H / 2, T_BOX);
        atma_gfx_tilemap_cell(ATMA_TILEMAP_VISIBLE_W / 2,
                              ATMA_TILEMAP_VISIBLE_H / 2, T_BOX);
        atma_gfx_tilemap_cell(ATMA_TILEMAP_VISIBLE_W / 2 - 1,
                              ATMA_TILEMAP_VISIBLE_H / 2 - 1, T_BOX);
        atma_gfx_tilemap_cell(ATMA_TILEMAP_VISIBLE_W / 2,
                              ATMA_TILEMAP_VISIBLE_H / 2 - 1, T_BOX);
    }
    if (atma_input_pressed() & ATMA_BTN_START) atma_quit();
}

static void on_init(void)
{
    /* Palette entries for tile pixels 1..8, and the offset-1 bank
     * (0x10..0x1F) in blue: offset columns recolor, everything else
     * keeps the base colors. */
    atma_gfx_palette_set(1, 255,   0,   0);  /* red            */
    atma_gfx_palette_set(2,   0, 255,   0);  /* green          */
    atma_gfx_palette_set(3, 255, 255,   0);  /* yellow         */
    atma_gfx_palette_set(4,   0, 255, 255);  /* cyan           */
    atma_gfx_palette_set(5, 255, 255, 255);  /* white          */
    atma_gfx_palette_set(6, 255,   0, 255);  /* magenta        */
    atma_gfx_palette_set(7, 255, 128,   0);  /* orange         */
    atma_gfx_palette_set(8,   0,   0,   0);  /* black          */

    atma_gfx_palette_set(0x11,   0,   0, 255);  /* blue        */
    atma_gfx_palette_set(0x12,   0,  96, 255);  /* sky         */
    atma_gfx_palette_set(0x13,   0,  40, 160);  /* deep        */
    atma_gfx_palette_set(0x14,  80, 160, 255);  /* light blue  */

    atma_gfx_tile_set(T_SOLID_RED, tile_solid_red);
    atma_gfx_tile_set(T_SOLID_GREEN, tile_solid_green);
    atma_gfx_tile_set(T_CHECKER, tile_checker);
    atma_gfx_tile_set(T_SPLIT, tile_split);
    atma_gfx_tile_set(T_GRADIENT, tile_gradient);
    atma_gfx_tile_set(T_BOX, tile_box);

    world_build();

    /* Attach and focus. From here the window is the world's cache:
     * every world_scroll call repaints it. */
    atma_gfx_tilemap_world_set(world, WORLD_W, WORLD_H, 0, 0);
}

int main(void)
{
    /* Field order: target_fps, cpu_speed, init, update, render,
     * shutdown (see atma_config in engine.h). 50 fps: the scroll is
     * cell-stepped; watch the leading edge on a real Next. */
    atma_config cfg = { 50, ATMA_CPU_FASTEST, on_init, on_update, 0, 0 };
    return atma_run(&cfg);
}
