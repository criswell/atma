/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

/**
 * \file tilemap_backend.h
 * \brief The backend streaming contract for the big-tilemap world.
 *
 * Internal seam between src/core/tilemap.c (policy: camera state, map
 * lookups, clamping) and each platform backend (mechanism: how a 40x32
 * cell patch reaches the display). Not installed with the public
 * headers; games never see it.
 */

#ifndef ATMA_TILEMAP_BACKEND_H
#define ATMA_TILEMAP_BACKEND_H

#include "atma/types.h"

/**
 * \brief Paint the hardware window so its visible core shows the world
 *        at camera cell (\p cam_col, \p cam_row).
 *
 * Policy C, the full repaint: the window is always a pure function of
 * the camera. Backends must be safe to call mid-frame; the engine calls
 * this from world_set and world_scroll with no vblank obligation.
 *
 * \param cam_col Camera column in world cells.
 * \param cam_row Camera row in world cells.
 */
void atma_tilemap_backend_repaint(u8 cam_col, u8 cam_row);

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
