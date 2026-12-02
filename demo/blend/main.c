/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You may not use this file except in compliance with the License. */

/**
 * \file main.c
 * \brief Blend demo "smoke over battlefield"
 *
 * Is it a good looking smoke? No.
 *
 * Does it look like a battlefield? Again, no.
 *
 * But hey, it shows off the blend.
 *
 * The transparency compare is per layer, before the blend add, so a
 * blend result that lands on black still displays; only layer pixels
 * holding the key colour drop out.
 *
 * The tilemap never shows through a key-colour Layer 2 pixel in blend
 * mode: the compositor feeds the tilemap into the blend only where L2
 * is opaque, and gives L2-transparent pixels the NR 0x4A fallback
 * colour instead. So in the blended presentation the L2 backdrop is
 * the BIAS neutral (level 5), not the key: neutral + tilemap - 5 =
 * tilemap, and the battlefield shows. Verified against the core VHDL
 * blend cascade (mode 111 output order) and in MAME. The stipple
 * fallback keeps the key backdrop: with no blend it leans on L2
 * transparency to show the tilemap.
 *
 * The demo is the regression test: if the wrong presentation shows on a
 * 3.1.1+ machine, the caps branch or the 0x15 write regressed. FIRE2
 * flips presentations at runtime, so both paths stay exercisable on a
 * blend-capable machine too.
 */

#include "atma/engine.h"

/* Smoke palette entries: the gray ramp. P_SMOKE_MID must sit at level 5
 * (the BIAS identity): it doubles as the blended presentation's backdrop,
 * where neutral + tilemap - 5 = tilemap. Dark and rim shade the backdrop
 * both ways. All battlefield entries stay above level 0 in every channel:
 * Layer 2 keys on the COLOUR (NextReg 0x14, entry 0's black) on every
 * backend, so an index that quantizes to black vanishes everywhere.
 * Entry 0 is the engine-owned key. */
#define P_SKY       1  /* dark blue */
#define P_GRASS     2  /* green */
#define P_GRASS_HI  3  /* lighter green */
#define P_DIRT      4  /* brown */
#define P_CRATER    5  /* dark brown ring */
#define P_CRATER_IN 6  /* near-black, but above level 0 */

/* Smoke palette entries: the gray ramp. P_SMOKE_MID must sit at level 5
 * (the BIAS identity): it doubles as the blended presentation's backdrop,
 * where neutral + tilemap - 5 = tilemap. Dark and rim shade the backdrop
 * both ways. */
#define P_SMOKE_DARK 9
#define P_SMOKE_MID  10
#define P_SMOKE_RIM  11

/* Tile ids for the map. */
#define T_SKY    1
#define T_GRASS  2
#define T_RIDGE  3
#define T_CRATER 4

#define PUFF_N    3
#define PUFF_SIZE 16

/* Tile pixels, 4bpp: eight rows of four bytes, high nibble = left
 * pixel, low nibble = right pixel. All battlefield tiles are opaque,
 * so the whole screen is covered and nothing falls through to the ULA. */

static const u8 tile_sky[ATMA_TILE_BYTES] = {
    0x11, 0x11, 0x11, 0x11,
    0x11, 0x11, 0x11, 0x11,
    0x11, 0x11, 0x11, 0x11,
    0x11, 0x11, 0x11, 0x11,
    0x11, 0x11, 0x11, 0x11,
    0x11, 0x11, 0x11, 0x11,
    0x11, 0x11, 0x11, 0x11,
    0x11, 0x11, 0x11, 0x11
};

/* Two greens in a checker: grass texture from adjacent tiles. */
static const u8 tile_grass[ATMA_TILE_BYTES] = {
    0x23, 0x23, 0x23, 0x23,
    0x32, 0x32, 0x32, 0x32,
    0x23, 0x23, 0x23, 0x23,
    0x32, 0x32, 0x32, 0x32,
    0x23, 0x23, 0x23, 0x23,
    0x32, 0x32, 0x32, 0x32,
    0x23, 0x23, 0x23, 0x23,
    0x32, 0x32, 0x32, 0x32
};

/* Sky above, dark grass below: the horizon line. */
static const u8 tile_ridge[ATMA_TILE_BYTES] = {
    0x11, 0x11, 0x11, 0x11,
    0x11, 0x11, 0x11, 0x11,
    0x22, 0x22, 0x22, 0x22,
    0x22, 0x22, 0x22, 0x22,
    0x22, 0x22, 0x22, 0x22,
    0x22, 0x22, 0x22, 0x22,
    0x22, 0x22, 0x22, 0x22,
    0x22, 0x22, 0x22, 0x22
};

/* Dirt field, dark ring, darker centre: an impact crater. */
static const u8 tile_crater[ATMA_TILE_BYTES] = {
    0x44, 0x44, 0x44, 0x44,
    0x45, 0x55, 0x55, 0x54,
    0x45, 0x66, 0x66, 0x54,
    0x45, 0x66, 0x66, 0x54,
    0x45, 0x66, 0x66, 0x54,
    0x45, 0x55, 0x55, 0x54,
    0x44, 0x44, 0x44, 0x44,
    0x44, 0x44, 0x44, 0x44
};

/* The one smoke asset, 16x16, drawn as a character map so the shape
 * reads: '.' = backdrop (key 0 or BIAS neutral, per presentation),
 * 'a' = dark, 'b' = mid, 'c' = rim. The '.' decodes to the entry set by
 * smoke_backdrop() below; decoded once at init into the arrays both
 * presentations use. */
static const char *smoke_art[PUFF_SIZE] = {
    "................",
    ".....ccc........",
    "...ccbbb........",
    "..cbbbbbaa......",
    ".cbbbaaaaaa.....",
    ".cbbaaaaaaaa....",
    "cbbaaaaaaaaaa...",
    "cbaaaaaaaaaab...",
    "cbaaaaaaaaaab...",
    "cbaaaaaaaaabb...",
    ".caaaaaaaabbb...",
    ".caaaaaaaabb....",
    "..caaaaabbb.....",
    "..ccaaabbb......",
    "....ccccc.......",
    "................"
};

/* smoke_px: the blit presentation (indices, backdrop = passthrough).
 * smoke_shape: every smoke pixel's bit (the erase mask, ink backdrop).
 * smoke_stipple: checkerboard of the shape (the fallback mask). */
static u8 smoke_px[PUFF_SIZE * PUFF_SIZE];
static u8 smoke_shape[PUFF_SIZE * 2];
static u8 smoke_stipple[PUFF_SIZE * 2];

/** L2 backdrop index: key 0 (stipple) or P_SMOKE_MID (blended). */
static u8 smoke_backdrop;

/* Puff placement and motion: fixed columns, staggered heights, rising
 * at three speeds so the blend is seen in motion, wrapping at the top. */
static const u8 puff_x[PUFF_N] = { 40, 116, 192 };
static const u8 puff_speed[PUFF_N] = { 1, 2, 3 };
static i16 puff_y[PUFF_N];

/** 0 = stipple presentation, 1 = hardware blend. Set once at init:
 * hardware blend only when the core has it AND the player has not
 * forced stipple with the toggle (see on_update). */
static u8 smoke_blended;

/**
 * \brief Decode the character map into the three presentation arrays.
 */
static void smoke_build(void)
{
    u8 x, y;
    u8 rowb;

    for (y = 0; y < PUFF_SIZE; ++y) {
        for (x = 0; x < PUFF_SIZE; ++x) {
            char c = smoke_art[y][x];
            u8 idx = smoke_backdrop;

            if (c == 'a') idx = P_SMOKE_DARK;
            else if (c == 'b') idx = P_SMOKE_MID;
            else if (c == 'c') idx = P_SMOKE_RIM;

            smoke_px[y * PUFF_SIZE + x] = idx;
            rowb = (u8)(y * 2 + x / 8);
            if (idx != smoke_backdrop) {
                smoke_shape[rowb] |= (u8)(0x80 >> (x & 7));
                if (((x + y) & 1) == 0) {
                    smoke_stipple[rowb] |= (u8)(0x80 >> (x & 7));
                }
            }
        }
    }
}

static void puff_draw(u8 i)
{
    if (smoke_blended) {
        atma_gfx_blit(puff_x[i], puff_y[i], PUFF_SIZE, PUFF_SIZE, smoke_px);
    } else {
        atma_gfx_mask(puff_x[i], puff_y[i], PUFF_SIZE, PUFF_SIZE,
                      smoke_stipple, P_SMOKE_MID);
    }
}

/**
 * \brief Switch presentations and repaint the whole effect.
 *
 * Shared by init and the runtime toggle: the backdrop the whole frame
 * decodes against depends on the presentation, so a switch rebuilds
 * the arrays and clears both layers' stale pixels.
 */
static void presentation_apply(void)
{
    u8 i;

    smoke_backdrop = smoke_blended ? P_SMOKE_MID : 0;
    smoke_build();

    /* Layer 2 starts at the backdrop: key-0 transparent over the
     * battlefield in the stipple presentation; the BIAS neutral in the
     * blended one (neutral + tilemap - 5 = tilemap). */
    atma_gfx_clear(smoke_backdrop);
    atma_gfx_layer_blend(smoke_blended ? ATMA_BLEND_BIAS : ATMA_BLEND_OFF);

    for (i = 0; i < PUFF_N; ++i) {
        puff_y[i] = (i16)(30 + i * 55);
        puff_draw(i);
    }
}

static void on_init(void)
{
    u8 col, row;

    /* Hardware blend when the core has it; the player can force the
     * stipple look at runtime with the toggle (on_update). */
    smoke_blended = (atma_gfx_caps() & ATMA_GFX_CAP_BLEND_BIAS) != 0;

    /* Battlefield palette. Entry 0 stays engine-owned (the key). */
    atma_gfx_palette_set(P_SKY,       0,   0, 110);
    atma_gfx_palette_set(P_GRASS,     0,  95,   0);
    atma_gfx_palette_set(P_GRASS_HI,  30, 145,  20);
    atma_gfx_palette_set(P_DIRT,    115,  75,  35);
    atma_gfx_palette_set(P_CRATER,   65,  42,  25);
    atma_gfx_palette_set(P_CRATER_IN, 42,  36,  30);
    atma_gfx_palette_set(P_SMOKE_DARK,  92,  92,  92);
    atma_gfx_palette_set(P_SMOKE_MID,  182, 182, 182);
    atma_gfx_palette_set(P_SMOKE_RIM,  255, 255, 255);

    /* Battlefield: sky, a ridge line, cratered grass below. */
    atma_gfx_tile_set(T_SKY, tile_sky);
    atma_gfx_tile_set(T_GRASS, tile_grass);
    atma_gfx_tile_set(T_RIDGE, tile_ridge);
    atma_gfx_tile_set(T_CRATER, tile_crater);

    for (row = 0; row < 10; ++row) {
        for (col = 0; col < ATMA_TILEMAP_VISIBLE_W; ++col) {
            atma_gfx_tilemap_cell(col, row, T_SKY);
        }
    }
    for (col = 0; col < ATMA_TILEMAP_VISIBLE_W; ++col) {
        atma_gfx_tilemap_cell(col, 10, T_RIDGE);
    }
    for (row = 11; row < ATMA_TILEMAP_VISIBLE_H; ++row) {
        for (col = 0; col < ATMA_TILEMAP_VISIBLE_W; ++col) {
            atma_gfx_tilemap_cell(col, row,
                                  (u8)((col * 5 + row * 3) % 13
                                           ? T_GRASS : T_CRATER));
        }
    }

    presentation_apply();
}

static void on_update(void)
{
    /* FIRE2 (M): flip presentations live. The stipple look is a real
     * option, not just an old-core degrade: an aesthetic choice, or
     * per-effect (some art stippled, some blended). */
    if (atma_input_pressed() & ATMA_BTN_FIRE2) {
        smoke_blended = !smoke_blended;
        presentation_apply();
    }

    if (atma_input_pressed() & ATMA_BTN_START) atma_quit();
}

static void on_render(void)
{
    u8 i;

    for (i = 0; i < PUFF_N; ++i) {
        /* Erase the old spot (backdrop: passthrough in stipple, neutral
         * in blend), rise, wrap just above the top edge, draw. */
        atma_gfx_mask(puff_x[i], puff_y[i], PUFF_SIZE, PUFF_SIZE,
                      smoke_shape, smoke_backdrop);
        puff_y[i] -= puff_speed[i];
        if (puff_y[i] < -PUFF_SIZE) puff_y[i] = ATMA_SCREEN_H;
        puff_draw(i);
    }
}

int main(void)
{
    /* Field order: target_fps, cpu_speed, init, update, render,
     * shutdown (see atma_config in engine.h). */
    atma_config cfg = { 60, ATMA_CPU_FASTEST, on_init, on_update,
                        on_render, 0 };
    return atma_run(&cfg);
}
