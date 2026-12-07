/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

/**
 * \file test_tilemap.c
 * \brief Unit tests for the big-tilemap world policy (src/core/tilemap.c):
 *        camera clamping, out-of-map lookups and repaint handoff.
 *
 * The zxn backend is not linkable here (z88dk-only); the world policy is
 * pure C99 and runs against a stub backend that records repaint calls.
 * The host backend's repaint is a straight loop over the same policy
 * functions and is exercised by the demo gate.
 */

#include "test_harness.h"
#include "atma/gfx.h"
#include "../src/core/tilemap_backend.h"

/** Repaint call recorder: last camera passed, number of calls. */
static u8 last_repaint_col = 0xFF;
static u8 last_repaint_row = 0xFF;
static int repaint_calls;

/** Backend stub: records the camera, looks up nothing. */
void atma_tilemap_backend_repaint(u8 cam_col, u8 cam_row)
{
    last_repaint_col = cam_col;
    last_repaint_row = cam_row;
    ++repaint_calls;
}

/** A small world with a known value at one cell. */
#define TEST_WORLD_W 128
#define TEST_WORLD_H 128
static u16 cells[TEST_WORLD_W * TEST_WORLD_H];

static void world_reset(void)
{
    u32 i;
    for (i = 0; i < (u32)(TEST_WORLD_W * TEST_WORLD_H); ++i)
        cells[i] = 0;
    cells[100 * TEST_WORLD_W + 50] = 0x1234;
}

/** Tests run in sequence; each starts from a known state. */
static void world_attach(u8 col, u8 row)
{
    world_reset();
    repaint_calls = 0;
    last_repaint_col = 0xFF;
    last_repaint_row = 0xFF;
    atma_gfx_tilemap_world_set(cells, TEST_WORLD_W, TEST_WORLD_H, col, row);
}

static void test_attach_centre(void)
{
    world_attach(10, 20);

    CHECK(atma_tilemap_world_cells() == cells);
    CHECK(atma_tilemap_world_width() == TEST_WORLD_W);
    CHECK(atma_tilemap_world_height() == TEST_WORLD_H);
    CHECK(atma_tilemap_world_cam_col() == 10);
    CHECK(atma_tilemap_world_cam_row() == 20);
    CHECK(repaint_calls == 1);
    CHECK(last_repaint_col == 10 && last_repaint_row == 20);
}

static void test_attach_clamps_camera(void)
{
    /* A camera past the map edge rides the edge: the max camera is
     * WORLD - VISIBLE (the visible core stays on the map). */
    world_attach(255, 255);
    CHECK(atma_tilemap_world_cam_col()
          == TEST_WORLD_W - ATMA_TILEMAP_VISIBLE_W);
    CHECK(atma_tilemap_world_cam_row()
          == TEST_WORLD_H - ATMA_TILEMAP_VISIBLE_H);
    CHECK(repaint_calls == 1);

    world_attach(0, 0);
    CHECK(atma_tilemap_world_cam_col() == 0);
    CHECK(atma_tilemap_world_cam_row() == 0);
}

static void test_detach_null_stops_repaints(void)
{
    world_attach(0, 0);
    atma_gfx_tilemap_world_set(0, 0, 0, 5, 5);
    CHECK(atma_tilemap_world_cells() == 0);

    /* Scroll with no world: no repaint, no crash. */
    repaint_calls = 0;
    atma_gfx_tilemap_world_scroll(3, 4);
    CHECK(repaint_calls == 0);
}

static void test_scroll_updates_camera_and_repaints(void)
{
    world_attach(0, 0);

    atma_gfx_tilemap_world_scroll(30, 40);
    CHECK(atma_tilemap_world_cam_col() == 30);
    CHECK(atma_tilemap_world_cam_row() == 40);
    CHECK(repaint_calls == 2); /* attach + scroll */
    CHECK(last_repaint_col == 30 && last_repaint_row == 40);

    /* Clamped at the map edge, same as attach. */
    atma_gfx_tilemap_world_scroll(250, 0);
    CHECK(atma_tilemap_world_cam_col()
          == TEST_WORLD_W - ATMA_TILEMAP_VISIBLE_W);
    CHECK(atma_tilemap_world_cam_row() == 0);
}

static void test_world_at_edges_are_tile_zero(void)
{
    world_attach(0, 0);

    /* Inside the map: the value lands. */
    CHECK(atma_tilemap_world_at(50, 100) == 0x1234);

    /* Out of the map on any side: tile 0 filler, no attributes. */
    CHECK(atma_tilemap_world_at(-1, 100) == 0);
    CHECK(atma_tilemap_world_at(50, -1) == 0);
    CHECK(atma_tilemap_world_at(TEST_WORLD_W, 100) == 0);
    CHECK(atma_tilemap_world_at(50, TEST_WORLD_H) == 0);

    /* Far out of range, negative and positive both: garbage coords
     * must never alias into the array. */
    CHECK(atma_tilemap_world_at(-1000, -1000) == 0);
    CHECK(atma_tilemap_world_at(1000, 1000) == 0);
    CHECK(atma_tilemap_world_at(TEST_WORLD_W, 100) == 0);
    CHECK(atma_tilemap_world_at(50, TEST_WORLD_H) == 0);
}

static void test_world_at_row_negative_col_positive_is_zero(void)
{
    /* The aliasing case: a negative col with a positive row must not
     * fold onto an earlier row's cells. Cell (50, 100) holds a value;
     * (-world_w + 50, 101) would alias onto it without both guards. */
    world_attach(0, 0);
    CHECK(atma_tilemap_world_at(-TEST_WORLD_W + 50, 101) == 0);
    CHECK(atma_tilemap_world_at(-TEST_WORLD_W + 50, 100) == 0);
}

static void test_small_world_edges_are_filler(void)
{
    /* A world smaller than the visible window: the camera clamps to 0
     * and the out-of-world columns read tile 0, so the backdrop shows
     * instead of aliasing into row 0. */
    static u16 small[7 * 5];
    u16 i;

    for (i = 0; i < 7 * 5; ++i) small[i] = 0x0042;

    repaint_calls = 0;
    atma_gfx_tilemap_world_set(small, 7, 5, 200, 200);
    CHECK(atma_tilemap_world_cam_col() == 0);
    CHECK(atma_tilemap_world_cam_row() == 0);
    CHECK(repaint_calls == 1);

    /* Inside: the value; right of col 7 and below row 5: filler. */
    CHECK(atma_tilemap_world_at(6, 4) == 0x0042);
    CHECK(atma_tilemap_world_at(7, 4) == 0);
    CHECK(atma_tilemap_world_at(6, 5) == 0);
    CHECK(atma_tilemap_world_at(7, 5) == 0);
}

int main(void)
{
    test_attach_centre();
    test_attach_clamps_camera();
    test_detach_null_stops_repaints();
    test_scroll_updates_camera_and_repaints();
    test_world_at_edges_are_tile_zero();
    test_world_at_row_negative_col_positive_is_zero();
    test_small_world_edges_are_filler();
    TEST_MAIN_END();
}
