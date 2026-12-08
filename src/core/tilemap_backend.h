/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

/**
 * \file tilemap_backend.h
 * \brief The backend streaming contract for the big-tilemap world.
 *
 * Internal seam between src/core/tilemap.c (policy: camera state, the
 * circular window bookkeeping, when to stream vs repaint) and each
 * platform backend (mechanism: how cells reach the display). Not
 * installed with the public headers; games never see it.
 *
 * The hardware window is a circular buffer of map columns and rows.
 * Core tracks, per axis, a head (the map column/row that anchors the
 * circle) and a base (the world coordinate that anchor holds). Map
 * cell (row r, col c) shows world cell
 *
 *     (base_x + (c - head_x) mod W_map, base_y + (r - head_y) mod H_map)
 *
 * and the visible core reads the 32x24 patch starting RING cells in
 * from the head on both axes. A one-cell camera step rotates the head
 * by one and streams the one column or row that rotated past, landing
 * in the ring. Backends only ever see the three primitives below.
 */

#ifndef ATMA_TILEMAP_BACKEND_H
#define ATMA_TILEMAP_BACKEND_H

#include "atma/types.h"

/**
 * \brief Paint the whole 40x32 window from the world at camera cell
 *        (\p cam_col, \p cam_row).
 *
 * The attach/jump path: core calls this on world attach and whenever
 * the camera moves more than the ring slack in a step. After the call
 * core resets its head/base state, so the backend may treat it as
 * "window = pure function of camera".
 *
 * \param cam_col Camera column in world cells.
 * \param cam_row Camera row in world cells.
 */
void atma_tilemap_backend_repaint(u8 cam_col, u8 cam_row);

/**
 * \brief Write one entry into the hardware window map.
 *
 * The streaming path's only write primitive. \p map_col/\p map_row are
 * hardware map coordinates (0..39, 0..31); \p entry is the full
 * ATMA_TILE_* encoded cell. Backends must be safe to call mid-frame:
 * streaming lands in ring cells the display is not reading.
 *
 * \param map_col Hardware map column, 0..ATMA_TILEMAP_W-1.
 * \param map_row Hardware map row, 0..ATMA_TILEMAP_H-1.
 * \param entry Tilemap entry: tile number with ATMA_TILE_* attributes.
 */
void atma_tilemap_backend_stream_cell(u8 map_col, u8 map_row, u16 entry);

/**
 * \brief Set the window's pixel scroll offset within the map surface.
 *
 * Core derives the offset from the circular head: the visible core
 * starts (head + RING) cells in, so the offset advances 8px per
 * camera cell and wraps at the map surface naturally. X is 0..319,
 * Y is 0..255.
 *
 * \param px_x Surface pixel offset for the X axis.
 * \param px_y Surface pixel offset for the Y axis.
 */
void atma_tilemap_backend_scroll_hw(u16 px_x, u16 px_y);

/**
 * \brief Apply a classic atma_gfx_tilemap_scroll request to the world.
 *
 * Core-side policy for the classic scroll call while a world is
 * attached, so every backend routes the request through the same
 * code instead of duplicating it. The request is an absolute camera
 * position in world pixels: the camera lands on the cell containing
 * world pixel (x, y). Sub-cell remainders are discarded (the camera
 * moves in whole cells); positions off any edge clamp there, exactly
 * like atma_gfx_tilemap_world_scroll. No-op without an attached
 * world.
 *
 * \param x Camera position in world pixels, X axis.
 * \param y Camera position in world pixels, Y axis.
 */
void atma_tilemap_scroll_world(i16 x, i16 y);

/** \brief The attached world map (NULL when detached). */
const u16 *atma_tilemap_world_cells(void);

/** \brief World width in cells, as passed at attach (0 when detached). */
u16 atma_tilemap_world_width(void);

/** \brief World height in cells, as passed at attach (0 when detached). */
u16 atma_tilemap_world_height(void);

/** \brief Camera column, world cells. */
u8 atma_tilemap_world_cam_col(void);

/** \brief Camera row, world cells. */
u8 atma_tilemap_world_cam_row(void);

/** \brief Circular head: hardware map column holding base_x. */
u8 atma_tilemap_world_head_x(void);

/** \brief Circular head: hardware map row holding base_y. */
u8 atma_tilemap_world_head_y(void);

/** \brief Circular base: world column held at hardware map column
 *        head_x (valid while a world is attached). */
i16 atma_tilemap_world_base_x(void);

/** \brief Circular base: world row held at hardware map row head_y. */
i16 atma_tilemap_world_base_y(void);

/**
 * \brief World entry at (\p col, \p row), tile 0 outside the map.
 *
 * Both negative and over-large coordinates return 0 (tile 0, no
 * attributes: transparent), so maps smaller than the window and
 * cameras past an edge compose cleanly. Dimensions come from the
 * world_state accessors above.
 */
u16 atma_tilemap_world_at(i32 col, i32 row);

#endif
