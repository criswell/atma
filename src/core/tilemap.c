/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

/**
 * \file tilemap.c
 * \brief The big-tilemap world: the camera and the repaint policy shared
 *        by every backend. The streaming backend implements the repaint
 *        primitive declared in tilemap_backend.h.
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

/** \brief The camera's max cell on one axis: the core stays on the map. */
static u8 cam_max(u16 extent)
{
    i32 max_cell = (i32)extent - ATMA_TILEMAP_VISIBLE_W;
    if (max_cell <= 0) return 0;
    if (max_cell > 255) return 255;
    return (u8)max_cell;
}

/** \brief The camera's max row: same rule, own name for readability. */
static u8 cam_max_row(u16 extent)
{
    i32 max_cell = (i32)extent - ATMA_TILEMAP_VISIBLE_H;
    if (max_cell <= 0) return 0;
    if (max_cell > 255) return 255;
    return (u8)max_cell;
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
    if (col > cam_max(w)) col = cam_max(w);
    if (row > cam_max_row(h)) row = cam_max_row(h);

    cam_col = col;
    cam_row = row;

    atma_tilemap_backend_repaint(cam_col, cam_row);
}

void atma_gfx_tilemap_world_scroll(u8 col, u8 row)
{
    if (!world) return;

    /* The same clamp as world_set: the map does not wrap, and an
     * out-of-range camera rides the edge rather than reading filler. */
    if (col > cam_max(world_w)) col = cam_max(world_w);
    if (row > cam_max_row(world_h)) row = cam_max_row(world_h);

    cam_col = col;
    cam_row = row;

    atma_tilemap_backend_repaint(cam_col, cam_row);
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
