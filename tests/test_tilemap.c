/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

/**
 * \file test_tilemap.c
 * \brief Unit tests for the big-tilemap world policy (src/core/tilemap.c):
 *        camera clamping, out-of-map lookups, the circular window and
 *        the stream-vs-repaint routing.
 *
 * The zxn backend is not linkable here (z88dk-only); the world policy is
 * pure C99 and runs against a stub backend that simulates the hardware
 * window (a 40x32 array of entries plus the scroll offsets). The stream
 * tests repaint at a camera, then step the camera cell by cell and
 * require the simulated window to match a straight repaint at every
 * step — the C-path/A-path equivalence the engine relies on.
 */

#include "test_harness.h"
#include "atma/gfx.h"
#include "../src/core/tilemap_backend.h"

/** Repaint call recorder: last camera passed, number of calls. */
static u8 last_repaint_col = 0xFF;
static u8 last_repaint_row = 0xFF;
static int repaint_calls;

/** Stream call recorder: last cell + entry, number of calls. */
static int stream_calls;
static u8 last_stream_col, last_stream_row;
static u16 last_stream_entry;

/** Scroll recorder: last surface offset, number of calls. */
static int scroll_calls;
static u16 last_scroll_x, last_scroll_y;

/** The simulated hardware window, what the stub backend stores. */
static u16 hw[ATMA_TILEMAP_W * ATMA_TILEMAP_H];

void atma_tilemap_backend_repaint(u8 cam_col, u8 cam_row)
{
    u16 w = atma_tilemap_world_width();
    u16 h = atma_tilemap_world_height();
    i32 base_col = (i32)cam_col - ATMA_TILEMAP_RING;
    i32 base_row = (i32)cam_row - ATMA_TILEMAP_RING;
    i32 mx, my;

    last_repaint_col = cam_col;
    last_repaint_row = cam_row;
    ++repaint_calls;

    for (my = 0; my < ATMA_TILEMAP_H; ++my) {
        for (mx = 0; mx < ATMA_TILEMAP_W; ++mx) {
            i32 wx = base_col + mx;
            i32 wy = base_row + my;
            u16 e = 0;
            if (wx >= 0 && wx < (i32)w && wy >= 0 && wy < (i32)h)
                e = atma_tilemap_world_cells()[(u32)wy * w + (u32)wx];
            hw[my * ATMA_TILEMAP_W + mx] = e;
        }
    }
}

void atma_tilemap_backend_stream_cell(u8 map_col, u8 map_row, u16 entry)
{
    ++stream_calls;
    last_stream_col = map_col;
    last_stream_row = map_row;
    last_stream_entry = entry;
    hw[map_row * ATMA_TILEMAP_W + map_col] = entry;
}

void atma_tilemap_backend_scroll_hw(u16 px_x, u16 px_y)
{
    ++scroll_calls;
    last_scroll_x = px_x % (ATMA_TILEMAP_W * 8);
    last_scroll_y = px_y % (ATMA_TILEMAP_H * 8);
}

/** A world with a known value at one cell. */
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
    stream_calls = 0;
    scroll_calls = 0;
    last_repaint_col = 0xFF;
    last_repaint_row = 0xFF;
    atma_gfx_tilemap_world_set(cells, TEST_WORLD_W, TEST_WORLD_H, col, row);
}

/**
 * The hw window entry the policy says map cell (mx,my) should hold:
 * the circle's world cell for that map cell,
 *
 *     world_at(base_x + (mx - head_x) mod 40,
 *              base_y + (my - head_y) mod 32)
 *
 * which is what the hardware fetch reads there. A fresh repaint
 * produces the same picture (the visible cores agree cell for cell);
 * the map-local layout differs by the head rotation once streams have
 * rotated the circle, so the oracle must map through head/base, not
 * through the repaint's cam-4 offset.
 */
static u16 hw_expected(u8 mx, u8 my)
{
    i32 off_x = (i32)mx - (i32)atma_tilemap_world_head_x();
    i32 off_y = (i32)my - (i32)atma_tilemap_world_head_y();
    i32 wx, wy;

    if (off_x < 0) off_x += ATMA_TILEMAP_W;
    if (off_y < 0) off_y += ATMA_TILEMAP_H;

    wx = (i32)atma_tilemap_world_base_x() + off_x;
    wy = (i32)atma_tilemap_world_base_y() + off_y;

    if (wx < 0 || wx >= TEST_WORLD_W || wy < 0 || wy >= TEST_WORLD_H)
        return 0;
    return cells[wy * TEST_WORLD_W + wx];
}

/**
 * The whole hw window holds exactly the world cells the circle state
 * assigns — the invariant every path (repaint, stream) must keep.
 */
static void check_window_matches_repaint(int line)
{
    u8 mx, my;

    for (my = 0; my < ATMA_TILEMAP_H; ++my) {
        for (mx = 0; mx < ATMA_TILEMAP_W; ++mx) {
            u16 e = hw_expected(mx, my);
            if (hw[my * ATMA_TILEMAP_W + mx] != e) {
                ++harness_failed;
                fprintf(stderr,
                        "FAIL %s:%d (from %d): hw(%u,%u) = %04x, want %04x\n",
                        __FILE__, __LINE__, line, mx, my,
                        hw[my * ATMA_TILEMAP_W + mx], e);
                return;
            }
            ++harness_checks;
        }
    }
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
    CHECK(stream_calls == 0);
    check_window_matches_repaint(__LINE__);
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
    CHECK(repaint_calls == 2); /* attach + diagonal jump = repaint */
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

/**
 * Walk the camera one cell at a time across a band of the world and
 * require the window to equal a straight repaint at every step, in
 * every direction, including the boundary reversals.
 */
static void walk_axis(u8 axis, i32 from, i32 to, int line)
{
    i32 step = from <= to ? 1 : -1;
    i32 v;

    for (v = from; v != to + step; v += step) {
        u8 c = axis == 0 ? (u8)v : atma_tilemap_world_cam_col();
        u8 r = axis == 0 ? atma_tilemap_world_cam_row() : (u8)v;
        int before = repaint_calls;

        atma_gfx_tilemap_world_scroll(c, r);

        /* A one-cell step must stream, not repaint. The first walk
         * step starts from the attach repaint; count only new ones. */
        if (repaint_calls != before) {
            ++harness_failed;
            fprintf(stderr, "FAIL %s:%d (from %d): step repainted\n",
                    __FILE__, __LINE__, line);
            return;
        }
        check_window_matches_repaint(line);
    }
}

static void test_stream_x_right_then_left(void)
{
    u8 start_c = 10, start_r = 40;

    world_attach(start_c, start_r);

    /* Right across a band of the world: every step streams one column
     * and leaves the window equal to a repaint. */
    walk_axis(0, start_c, start_c + 10, __LINE__);
    CHECK(stream_calls > 0);

    /* Then back left: the reversal must keep the window correct. */
    walk_axis(0, start_c + 10, start_c, __LINE__);
    CHECK(stream_calls > 0);
}

static void test_stream_y_down_then_up(void)
{
    u8 start_c = 60, start_r = 30;

    world_attach(start_c, start_r);

    walk_axis(1, start_r, start_r + 10, __LINE__);
    walk_axis(1, start_r + 10, start_r, __LINE__);
    CHECK(stream_calls > 0);
}

static void test_stream_at_world_edge_stays_correct(void)
{
    /* Walk right to the map edge, then back: every step, including
     * the last, is a one-cell step and must stream, with the window
     * equal to a straight repaint the whole way. */
    u8 max_c = TEST_WORLD_W - ATMA_TILEMAP_VISIBLE_W;
    u8 max_r = TEST_WORLD_H - ATMA_TILEMAP_VISIBLE_H;

    world_attach(0, 0);

    walk_axis(0, 0, max_c, __LINE__);
    CHECK(atma_tilemap_world_cam_col() == max_c);
    walk_axis(1, 0, max_r, __LINE__);
    CHECK(atma_tilemap_world_cam_row() == max_r);

    /* And back to the origin. */
    walk_axis(0, max_c, 0, __LINE__);
    walk_axis(1, max_r, 0, __LINE__);
    CHECK(atma_tilemap_world_cam_col() == 0);
    CHECK(atma_tilemap_world_cam_row() == 0);
}

static void test_stream_overshoot_clamp_repaints(void)
{
    /* One past the edge: the clamp to max_c is a 2-cell effective
     * jump, which repaints — the window still matches, but through
     * the repaint path, not the stream. */
    u8 max_c = TEST_WORLD_W - ATMA_TILEMAP_VISIBLE_W;

    world_attach(max_c - 2, 0);
    repaint_calls = 0;
    stream_calls = 0;

    atma_gfx_tilemap_world_scroll((u8)(max_c + 1), 0);
    CHECK(atma_tilemap_world_cam_col() == max_c);
    CHECK(repaint_calls == 1);
    CHECK(stream_calls == 0);
    check_window_matches_repaint(__LINE__);
}

static void test_stream_known_value_moves_through_window(void)
{
    /* The marked cell (50,100) must appear in the simulated window
     * exactly when the camera patch covers it, tracked through the
     * stream path only (no repaints after attach). */
    u8 c;

    world_attach(30, 90);

    for (c = 30; c < 60; ++c) {
        u8 mx, my;
        int found = 0;

        atma_gfx_tilemap_world_scroll(c, 90);
        check_window_matches_repaint(__LINE__);

        /* Scan the window for the marked entry. */
        for (my = 0; my < ATMA_TILEMAP_H; ++my)
            for (mx = 0; mx < ATMA_TILEMAP_W; ++mx)
                if (hw[my * ATMA_TILEMAP_W + mx] == 0x1234) found = 1;

        /* Camera col c shows world cols c-4..c+35; the mark at col 50
         * is inside while c >= 50-35 && c <= 50+4. The repaint at
         * attach (cam 30) already covered the range for c = 30..33,
         * so only steps from 34 on must show it appear. */
        if (c >= 34)
            CHECK(found == ((i32)c >= 50 - 35 && (i32)c <= 50 + 4));
    }
}

static void test_diagonal_streams_jump_repaints(void)
{
    world_attach(10, 10);

    /* Diagonal step: two streams (one column + one row), no repaint. */
    stream_calls = 0;
    repaint_calls = 0;
    atma_gfx_tilemap_world_scroll(11, 11);
    CHECK(repaint_calls == 0);
    CHECK(stream_calls == ATMA_TILEMAP_H + ATMA_TILEMAP_W);
    check_window_matches_repaint(__LINE__);

    /* Multi-cell jump on one axis: repaint. */
    repaint_calls = 0;
    stream_calls = 0;
    atma_gfx_tilemap_world_scroll(20, 11);
    CHECK(repaint_calls == 1);
    CHECK(stream_calls == 0);
    check_window_matches_repaint(__LINE__);
}

/**
 * Walk the camera diagonally across the world and back: every (1,1)
 * and (-1,-1) step is two streams and the window must equal a
 * straight repaint at every step, boundary reversals included.
 */
static void test_stream_diagonal_walk(void)
{
    i32 c;
    i32 r;

    world_attach(20, 20);

    for (c = 20, r = 20; c < 30; ++c, ++r) {
        int before = repaint_calls;
        atma_gfx_tilemap_world_scroll((u8)(c + 1), (u8)(r + 1));
        if (repaint_calls != before) {
            ++harness_failed;
            fprintf(stderr, "FAIL %s:%d: diagonal step repainted\n",
                    __FILE__, __LINE__);
            return;
        }
        check_window_matches_repaint(__LINE__);
    }
    CHECK(atma_tilemap_world_cam_col() == 30);
    CHECK(atma_tilemap_world_cam_row() == 30);

    for (c = 30, r = 30; c > 20; --c, --r) {
        int before = repaint_calls;
        atma_gfx_tilemap_world_scroll((u8)(c - 1), (u8)(r - 1));
        if (repaint_calls != before) {
            ++harness_failed;
            fprintf(stderr, "FAIL %s:%d: reverse diagonal step repainted\n",
                    __FILE__, __LINE__);
            return;
        }
        check_window_matches_repaint(__LINE__);
    }
    CHECK(atma_tilemap_world_cam_col() == 20);
    CHECK(atma_tilemap_world_cam_row() == 20);
}

/**
 * The classic scroll request in world mode (atma_tilemap_scroll_world,
 * the policy every backend routes through): an absolute camera
 * position in world pixels.
 */
static void test_scroll_world_absolute_pixels(void)
{
    world_attach(10, 20);

    /* On-cell positions land exactly; a multi-cell move repaints. */
    repaint_calls = 0;
    stream_calls = 0;
    atma_tilemap_scroll_world(16 * 8, 24 * 8);
    CHECK(atma_tilemap_world_cam_col() == 16);
    CHECK(atma_tilemap_world_cam_row() == 24);
    CHECK(repaint_calls == 1);
    check_window_matches_repaint(__LINE__);

    /* One cell right: stream, not repaint. */
    repaint_calls = 0;
    stream_calls = 0;
    atma_tilemap_scroll_world(17 * 8, 24 * 8);
    CHECK(atma_tilemap_world_cam_col() == 17);
    CHECK(repaint_calls == 0);
    CHECK(stream_calls == ATMA_TILEMAP_H);
    check_window_matches_repaint(__LINE__);

    /* Sub-cell remainders discard: +7 px stays on the same cell and
     * moves nothing. */
    repaint_calls = 0;
    stream_calls = 0;
    atma_tilemap_scroll_world(17 * 8 + 7, 24 * 8 + 7);
    CHECK(atma_tilemap_world_cam_col() == 17);
    CHECK(atma_tilemap_world_cam_row() == 24);
    CHECK(repaint_calls == 0);
    CHECK(stream_calls == 0);
}

static void test_scroll_world_clamps_at_edges(void)
{
    world_attach(5, 5);

    /* Negative pixels clamp to the origin: no wrap, no mod-256
     * truncation, the camera never leaves the map. */
    repaint_calls = 0;
    atma_tilemap_scroll_world(-8, -100);
    CHECK(atma_tilemap_world_cam_col() == 0);
    CHECK(atma_tilemap_world_cam_row() == 0);
    check_window_matches_repaint(__LINE__);

    /* Far overshoot: the camera rides the far edge. */
    repaint_calls = 0;
    atma_tilemap_scroll_world(3000, 3000);
    CHECK(atma_tilemap_world_cam_col()
          == TEST_WORLD_W - ATMA_TILEMAP_VISIBLE_W);
    CHECK(atma_tilemap_world_cam_row()
          == TEST_WORLD_H - ATMA_TILEMAP_VISIBLE_H);
    check_window_matches_repaint(__LINE__);
}

static void test_scroll_world_camera_byte_ceiling(void)
{
    /* A world wider than the camera's byte reach: the camera pins at
     * 255 (the documented ceiling; columns past 290 never display).
     * The clamp must cap, not wrap mod 256. */
    static u16 wide[300 * 32];
    u16 i;

    for (i = 0; i < 300 * 32; ++i) wide[i] = 0x0042;

    repaint_calls = 0;
    atma_gfx_tilemap_world_set(wide, 300, 32, 0, 0);
    CHECK(atma_tilemap_world_cam_col() == 0);
    CHECK(repaint_calls == 1);

    atma_tilemap_scroll_world(280 * 8, 0);  /* cell 280, past the cap */
    CHECK(atma_tilemap_world_cam_col() == 255);
    CHECK(atma_tilemap_world_cam_row() == 0);
    CHECK(repaint_calls == 2); /* attach + the clamped jump */
}

static void test_scroll_world_without_world_is_noop(void)
{
    /* Detached: the policy call does nothing, no crash. */
    world_attach(0, 0);
    atma_gfx_tilemap_world_set(0, 0, 0, 5, 5);

    repaint_calls = 0;
    stream_calls = 0;
    scroll_calls = 0;
    atma_tilemap_scroll_world(64, 64);
    CHECK(repaint_calls == 0);
    CHECK(stream_calls == 0);
    CHECK(scroll_calls == 0);
}

static void test_stream_scrolls_follow_head(void)
{
    u8 start_c = 5;

    world_attach(start_c, 12);

    /* Attach offset: head 0, RING cells in = 32px. */
    CHECK(scroll_calls >= 1);
    CHECK(last_scroll_x == ATMA_TILEMAP_RING * 8);

    /* One step right: the offset advances one cell (8px). */
    scroll_calls = 0;
    atma_gfx_tilemap_world_scroll(start_c + 1, 12);
    CHECK(scroll_calls == 1);
    CHECK(last_scroll_x == (u16)((ATMA_TILEMAP_RING + 1) * 8));

    /* Forty steps right wraps the surface back to 32px... the head
     * rotated fully around; the offset returns to the attach value. */
    {
        u8 c;
        for (c = start_c + 2; c <= start_c + 40; ++c)
            atma_gfx_tilemap_world_scroll(c, 12);
    }
    CHECK(last_scroll_x == ATMA_TILEMAP_RING * 8);
    check_window_matches_repaint(__LINE__);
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
    test_stream_x_right_then_left();
    test_stream_y_down_then_up();
    test_stream_at_world_edge_stays_correct();
    test_stream_overshoot_clamp_repaints();
    test_stream_known_value_moves_through_window();
    test_diagonal_streams_jump_repaints();
    test_stream_diagonal_walk();
    test_scroll_world_absolute_pixels();
    test_scroll_world_clamps_at_edges();
    test_scroll_world_camera_byte_ceiling();
    test_scroll_world_without_world_is_noop();
    test_stream_scrolls_follow_head();
    TEST_MAIN_END();
}
