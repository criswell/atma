/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

/**
 * \file tilemap.c
 * \brief The big-tilemap world: camera, circular-window bookkeeping and
 *        the stream-vs-repaint policy, shared by every backend. The
 *        backend side of the seam is tilemap_backend.h.
 *
 * Policy shape (C + A):
 *
 * - C, the full repaint, is the always-correct path: attach and any
 *   scroll step too big for the ring slack (more than one cell on an
 *   axis) repaint the whole window.
 * - A, the incremental edge stream, is the steady-state path: while
 *   the camera moves one cell at a time (either axis, diagonals
 *   included), the hardware map rotates circularly and only the
 *   trailing column/row is rewritten: 64 or 80 bytes per single-axis
 *   step, 144 for a diagonal, instead of 2560.
 *
 * The circular window: head_x/base_x (and the Y pair) say which world
 * column/row the hardware map's column/row `head` holds. Everything
 * else follows by offset, wrapping around the 40x32 map:
 *
 *     world_col(map_col) = base_x + (map_col - head_x) mod 40
 *
 * with the mod always taken in 0..39. The visible core reads the
 * window starting RING cells past the head on both axes; the ring
 * cells behind the head are scratch the streamer writes before the
 * display ever sees them.
 *
 * Pixel scroll: the core's top-left cell sits at map cell
 * (head_x + RING, head_y + RING), i.e. surface pixel
 * ((head_x + RING) * 8, (head_y + RING) * 8). The backend applies
 * that offset every time the head rotates; there is no separate
 * sub-cell scroll in world mode (camera moves in whole cells).
 *
 * \ingroup gfx
 */

#include "atma/gfx.h"
#include "tilemap_backend.h"

/** The game's big map, or NULL when no world is attached. */
static const u16 *world;
/** World dimensions in cells, as passed to world_set. */
static u16 world_w;
static u16 world_h;
/** Camera in world cells: the visible core's top-left cell. */
static u8 cam_col;
static u8 cam_row;

/**
 * \brief The camera's max cell on one axis: the core stays on the map. */
static u8 cam_max(u16 extent, u8 visible)
{
    i32 max_cell = (i32)extent - (i32)visible;
    if (max_cell <= 0) return 0;
    if (max_cell > 255) return 255;
    return (u8)max_cell;
}

/**
 * \brief Circular-window state.
 *
 * base_x is the world column held at hardware map column head_x; the
 * same pair exists for Y. i16 base: a 255-max camera plus a -4..35
 * map offset stays inside i16 with room to spare.
 */
static u8 head_x, head_y;
static i16 base_x, base_y;

/**
 * \brief World column shown at hardware map column \p map_col.
 *
 * (map_col - head_x) wrapped into 0..39, applied as an offset on
 * base_x, wrapping at the world edge via world_at's filler.
 */
static i16 world_col_of(u8 map_col)
{
    i32 off = (i32)map_col - (i32)head_x;
    if (off < 0) off += ATMA_TILEMAP_W;
    return (i16)(base_x + off);
}

/** \brief World row shown at hardware map row \p map_row. */
static i16 world_row_of(u8 map_row)
{
    i32 off = (i32)map_row - (i32)head_y;
    if (off < 0) off += ATMA_TILEMAP_H;
    return (i16)(base_y + off);
}

/**
 * \brief Reset the circle to a fresh 40x32 patch at the camera.
 *
 * The head anchors the map's top-left ring cell (0,0): the world cell
 * there is (cam - RING) on both axes, so the visible core reads
 * exactly the camera's patch and every map cell maps to its world
 * cell with no wrapping needed on a fresh paint.
 */
static void circle_reset(u8 col, u8 row)
{
    head_x = 0;
    head_y = 0;
    base_x = (i16)((i32)col - ATMA_TILEMAP_RING);
    base_y = (i16)((i32)row - ATMA_TILEMAP_RING);
}

/**
 * \brief Apply the current circle state to the hardware scroll.
 *
 * The window offset is where the visible core starts on the map
 * surface: (head + RING) cells in, times 8 pixels. head+RING maxes at
 * 39+4 = 43, i.e. 344px — 24px past the 320px surface. The map wraps
 * at 320, so the backend applies the offset mod 320, which reads the
 * same cells: surface column 344 is column 24, and the hardware map
 * fetch wraps rows exactly there. The register split in the backend
 * eats the 10th bit.
 */
static void circle_apply_scroll(void)
{
    u16 px_x = (u16)(((u16)head_x + ATMA_TILEMAP_RING) * 8);
    u16 px_y = (u16)(((u16)head_y + ATMA_TILEMAP_RING) * 8);

    atma_tilemap_backend_scroll_hw(px_x % (ATMA_TILEMAP_W * 8),
                                   px_y % (ATMA_TILEMAP_H * 8));
}

/**
 * \brief Rotate the circle one cell and restore the map invariant.
 *
 * The camera moved by one cell on one axis (d = +1 or -1). Rotating
 * the head and advancing the base leaves every map column's world
 * assignment untouched except one: the column whose offset wraps at
 * the map period. That column is rewritten in full — 64 or 80 bytes —
 * which restores
 *
 *     hw(mc, mr) = world_at(world_col_of(mc), world_row_of(mr))
 *
 * over the whole 40x32 map, ring cells included. The rewritten column
 * is the old head (d = +1) or the new head (d = -1), RING cells clear
 * of the visible core (the core starts at offset RING from the head),
 * so the display never sees the update land.
 *
 * \param axis 0 = X (column stream), 1 = Y (row stream).
 * \param d Camera step direction, +1 or -1.
 */
static void circle_step(u8 axis, i8 d)
{
    if (axis == 0) {
        u8 c;
        u8 free_col;

        if (d > 0) {
            /* d = +1: the old head's offset wraps 0 -> 39 under the
             * new state, so its world column jumps by +40 while the
             * world only moved +1: rewrite it. */
            free_col = head_x;
            head_x = (u8)((head_x + 1) % ATMA_TILEMAP_W);
            base_x = (i16)(base_x + 1);
        } else {
            /* d = -1: the new head's offset wraps 39 -> 0 under the
             * new state, so its world column jumps by -40 while the
             * world only moved -1: rewrite it. */
            head_x = (u8)((head_x + ATMA_TILEMAP_W - 1) % ATMA_TILEMAP_W);
            free_col = head_x;
            base_x = (i16)(base_x - 1);
        }

        for (c = 0; c < ATMA_TILEMAP_H; ++c) {
            atma_tilemap_backend_stream_cell(
                free_col, c,
                atma_tilemap_world_at(world_col_of(free_col),
                                      world_row_of(c)));
        }
    } else {
        u8 r;
        u8 free_row;

        if (d > 0) {
            free_row = head_y;
            head_y = (u8)((head_y + 1) % ATMA_TILEMAP_H);
            base_y = (i16)(base_y + 1);
        } else {
            head_y = (u8)((head_y + ATMA_TILEMAP_H - 1) % ATMA_TILEMAP_H);
            free_row = head_y;
            base_y = (i16)(base_y - 1);
        }

        for (r = 0; r < ATMA_TILEMAP_W; ++r) {
            atma_tilemap_backend_stream_cell(
                r, free_row,
                atma_tilemap_world_at(world_col_of(r),
                                      world_row_of(free_row)));
        }
    }

    /* The window's anchor moved: the pixel offset follows. */
    circle_apply_scroll();
}

void atma_gfx_tilemap_world_set(const u16 *cells, u16 w, u16 h,
                                u8 col, u8 row)
{
    if (!cells) {
        world = 0;
        return;
    }

    world = cells;
    world_w = w;
    world_h = h;

    /* A camera past the map edge reads world_at()'s tile 0 filler for
     * every cell; the screen would show the transparent backdrop.
     * Clamping instead keeps the view glued to the map edge, so an
     * overshooting scroll call cannot blank the picture. */
    if (col > cam_max(w, ATMA_TILEMAP_VISIBLE_W))
        col = cam_max(w, ATMA_TILEMAP_VISIBLE_W);
    if (row > cam_max(h, ATMA_TILEMAP_VISIBLE_H))
        row = cam_max(h, ATMA_TILEMAP_VISIBLE_H);

    cam_col = col;
    cam_row = row;

    /* Policy C: the full repaint is the attach path. The circle starts
     * fresh and the backend paints the whole patch; the pixel offset
     * re-anchors with it, since a previous circle's offset may be
     * anything. */
    circle_reset(cam_col, cam_row);
    atma_tilemap_backend_repaint(cam_col, cam_row);
    circle_apply_scroll();
}

void atma_gfx_tilemap_world_scroll(u8 col, u8 row)
{
    i32 dx;
    i32 dy;

    if (!world) return;

    /* The same clamp as world_set: the map does not wrap, and an
     * out-of-range camera rides the edge rather than reading filler. */
    if (col > cam_max(world_w, ATMA_TILEMAP_VISIBLE_W))
        col = cam_max(world_w, ATMA_TILEMAP_VISIBLE_W);
    if (row > cam_max(world_h, ATMA_TILEMAP_VISIBLE_H))
        row = cam_max(world_h, ATMA_TILEMAP_VISIBLE_H);

    dx = (i32)col - (i32)cam_col;
    dy = (i32)row - (i32)cam_row;
    cam_col = col;
    cam_row = row;

    /* Route by size: a step of one cell or less on each axis streams
     * (a diagonal is two rotations, X then Y); anything bigger (a
     * jump, a warp) repaints. The ring slack (RING cells per side) is
     * what makes the one-cell steps safe: each freed column/row is
     * RING cells off-screen before and after. */
    if (dx == 0 && dy == 0) {
        return;
    } else if (dx >= -1 && dx <= 1 && dy >= -1 && dy <= 1) {
        /* Diagonal included. Each circle_step restores the window
         * invariant on its own axis; the corner cell where the freed
         * column meets the freed row is rewritten by the second
         * stream with final coordinates, so the pair needs no
         * repaint. */
        if (dx != 0) circle_step(0, (i8)dx);
        if (dy != 0) circle_step(1, (i8)dy);
    } else {
        /* Jump or multi-cell step: repaint (policy C) and re-anchor
         * the circle: reset the head/base to the fresh-patch state
         * the backend just painted, so the next stream step builds
         * on the repaint's cells, not the pre-jump circle. The pixel
         * offset re-anchors with the repaint for the same reason. */
        circle_reset(cam_col, cam_row);
        atma_tilemap_backend_repaint(cam_col, cam_row);
        circle_apply_scroll();
    }
}

void atma_tilemap_scroll_world(i16 x, i16 y)
{
    i32 col;
    i32 row;
    i32 max_col;
    i32 max_row;

    if (!world) return;

    /* The classic scroll request, world mode: an absolute camera
     * position in world pixels. The camera lands on the cell
     * containing world pixel (x, y); sub-cell remainders are
     * discarded (the camera moves in whole cells, and C99 division
     * truncates toward zero, so -7 px is still cell 0). */
    col = (i32)x / 8;
    row = (i32)y / 8;

    /* Clamp in the wide domain BEFORE the u8 cast: a cast of an
     * out-of-range value wraps mod 256 and lands mid-map, while the
     * clamp keeps the edge-riding behavior of world_scroll. cam_max
     * saturates at 255, the camera's byte reach. */
    max_col = cam_max(world_w, ATMA_TILEMAP_VISIBLE_W);
    max_row = cam_max(world_h, ATMA_TILEMAP_VISIBLE_H);
    if (col < 0) col = 0;
    if (col > max_col) col = max_col;
    if (row < 0) row = 0;
    if (row > max_row) row = max_row;

    atma_gfx_tilemap_world_scroll((u8)col, (u8)row);
}

const u16 *atma_tilemap_world_cells(void)
{
    return world;
}

u16 atma_tilemap_world_width(void)
{
    return world_w;
}

u16 atma_tilemap_world_height(void)
{
    return world_h;
}

u8 atma_tilemap_world_cam_col(void)
{
    return cam_col;
}

u8 atma_tilemap_world_cam_row(void)
{
    return cam_row;
}

u8 atma_tilemap_world_head_x(void)
{
    return head_x;
}

u8 atma_tilemap_world_head_y(void)
{
    return head_y;
}

i16 atma_tilemap_world_base_x(void)
{
    return base_x;
}

i16 atma_tilemap_world_base_y(void)
{
    return base_y;
}

u16 atma_tilemap_world_at(i32 col, i32 row)
{
    /* Two guards, not one: without the lower bound a negative column
     * shifts a positive row onto the index expression's row band, which
     * reads inside the array on its wrong row. The upper bound holds
     * for every col below world_w, including negative ones. */
    if (col < 0 || col >= (i32)world_w ||
        row < 0 || row >= (i32)world_h)
        return 0;

    return world[(u32)row * world_w + (u32)col];
}
