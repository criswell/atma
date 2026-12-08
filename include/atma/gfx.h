/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

/**
 * \file gfx.h
 * \brief Graphics seam: screen clear, scanlines, palette, hardware
 *        sprites, Layer 2 pixel/blit writes and the text renderer's
 *        font format.
 *
 * The engine's display stack, back to front: ULA, tilemap, Layer 2,
 * sprites. "Background" in this header always means Layer 2, the
 * bitmap the pixel/blit primitives write. docs/graphics_layers.md is
 * the guide to the stack.
 */

#ifndef ATMA_GFX_H
#define ATMA_GFX_H

/**
 * \defgroup gfx Graphics
 * \brief Layer 2 fills, pixel/blit writes, the shared palette,
 *        hardware sprites and text.
 *
 * Deliberately minimal: Layer 2 fills, two Layer 2 write primitives
 * (pixel, blit) and hardware sprites, which every target machine can
 * do. Richer primitives belong in
 * game code or a helper layer on top; the text renderer (src/core/text.c)
 * is the first such helper, built on the blit, with its font format
 * defined below.
 * @{
 */

#include "types.h"

/**
 * \name Logical screen
 * \brief The ZX Next's 256x192, the ceiling for every backend.
 *
 * Compile-time constants so games can size loops and clamps without a
 * runtime lookup; atma_platform_info reports the same values.
 * @{
 */
#define ATMA_SCREEN_W 256
#define ATMA_SCREEN_H 192
/** @} */

/**
 * \name Font format limits
 * \brief Bounds of the engine's font format, not of the engine.
 *
 * The atma_font cell can be at most 8 pixels wide (one packed byte per
 * row, bit 7 leftmost) and 16 rows tall. These caps exist to size the
 * text renderer's glyph buffer; anything larger should be an art asset,
 * not text. The renderer bounds every loop with the font's own w and h,
 * so fonts smaller than the caps use only the buffer they need.
 * @{
 */
#define ATMA_FONT_W_MAX 8
#define ATMA_FONT_H_MAX 16
/** @} */

/** \brief Bytes in one 8x8, 4bpp tile. */
#define ATMA_TILE_BYTES (8 * 4)

/**
 * \name Tilemap geometry
 * \brief Fixed engine-owned tilemap dimensions.
 * @{
 */
#define ATMA_TILEMAP_W 40
#define ATMA_TILEMAP_H 32
#define ATMA_TILEMAP_VISIBLE_W 32
#define ATMA_TILEMAP_VISIBLE_H 24
#define ATMA_TILEMAP_RING 4
#define ATMA_MAX_TILES 256
/** @} */

/**
 * \name Tilemap entry flags
 * \brief Portability flags stored in the entry's high byte.
 *
 * Entry bits:
 * - 15-12: palette offset
 * - 11: mirror X
 * - 10: mirror Y
 * - 9: rotate 90 degrees clockwise
 * - 8: reserved, must be zero
 * - 7-0: tile number
 *
 * Compose static entries with these macros. Write 0 to bit 8.
 * Transforms apply rotation first, then mirroring, matching the
 * sprite attribute order (ATMA_SPR_ROTATE). The palette offset is
 * masked to 4 bits; values beyond 15 lose their higher bits.
 * @{
 */
#define ATMA_TILE_PALETTE_OFFSET(o) (((u16)(o) & 0x0F) << 12)
#define ATMA_TILE_MIRROR_X 0x0800
#define ATMA_TILE_MIRROR_Y 0x0400
#define ATMA_TILE_ROTATE   0x0200
#define ATMA_TILE_BLANK    0x0000
/** @} */

/**
 * \name Graphical layer priority flags
 * \brief Portability flags for setting the graphical layer ordering
 *
 * `atma` provides three graphical layers that are developer exposed,
 * - (S) Sprite Layer, where the sprites live
 * - (U) Tilemap Layer, where the tilemap lives, shares the ULA display pipeline
 * - (L) Layer 2, for blitting with primitives, static objects, or loaded images
 *
 * The layer priority determines which layer sits at the top, middle, and
 * bottom of the render chain. These flags are passed to `atma_gfx_layer_order()`
 * to set the layer priority in the render chain.
 *
 * The default setting is `ATMA_LAYER_PRIORITY_SLU`, which places the sprite
 * layer on top of layer 2 with the tilemap/ULA layer on the bottom.
 *
 * Full explanations of these layers (and others in the `atma` graphical
 * pipeline) can be found in [Graphical Layers Explained](../graphics_layers.md).
 * @{
 */
#define ATMA_LAYER_PRIORITY_SLU 0
#define ATMA_LAYER_PRIORITY_LSU 1
#define ATMA_LAYER_PRIORITY_SUL 2
#define ATMA_LAYER_PRIORITY_LUS 3
#define ATMA_LAYER_PRIORITY_USL 4
#define ATMA_LAYER_PRIORITY_ULS 5
/** @} */

/**
 * \name Graphics capability bits
 * \brief Features atma_gfx_caps() can report.
 *
 * A set bit means the mode works on this machine and is worth using.
 * A clear bit means the blend entry point will not write hardware for
 * that mode (it logs and does nothing). Bits exist only for features
 * some legal runtime target lacks; features every target has (tilemap,
 * sprites, Layer 2) get no bit, so games never gate on noise.
 * @{
 */
#define ATMA_GFX_CAP_BLEND_ADD  0x01  /**< Layer blend ADD: 3-bit add, clamp at 7. */
#define ATMA_GFX_CAP_BLEND_BIAS 0x02  /**< Layer blend BIAS: add then subtract 5, clamp. */
/** @} */

/**
 * \brief Pixel font type definition
 *
 * A font in the engine's text format, provided as game data (the engine
 * ships none; font8x8, converted by tools/font8x8_convert.py, is the
 * demo's font). The format:
 *
 * - glyph data is one packed byte per row, bit 7 = leftmost pixel,
 *   bit 0 = rightmost; set bit = ink pixel, clear bit = the existing
 *   pixel shows through;
 * - one glyph occupies h row-bytes, glyphs laid out glyph-major
 *   (consecutive rows of one glyph together, then the next glyph), so
 *   glyph G's first row is glyphs[(G - first) * h];
 * - w is the used width, 1..8: a 6-wide font uses the leftmost 6 bits
 *   of each row byte and advances the pen 6 pixels per character.
 *
 * \param glyphs count * h row bytes, glyph-major, MSB-left.
 * \param first Char code of glyphs[0] (usually 32, space).
 * \param count Number of glyphs (95 covers printable ASCII).
 * \param w Cell width in pixels, 1..ATMA_FONT_W_MAX; also the pen advance.
 * \param h Cell height in rows, 1..ATMA_FONT_H_MAX.
 */
typedef struct {
    const u8 *glyphs;   /**< count * h row bytes, glyph-major, MSB-left */
    u8 first;           /**< Char code of glyphs[0] (usually 32, space). */
    u8 count;           /**< Glyph count; 95 covers printable ASCII. */
    u8 w;               /**< Cell width in pixels, 1..ATMA_FONT_W_MAX. */
    u8 h;               /**< Cell height in rows, 1..ATMA_FONT_H_MAX. */
} atma_font;

/** \brief Core-side graphics init, driven by the engine. */
void atma_gfx_init(void);
/** \brief Core-side graphics shutdown, driven by the engine. */
void atma_gfx_shutdown(void);

/**
 * \brief Set the graphics layer priority.
 *
 * Provided the backend supports it, this sets the graphical layer priority.
 * Returns the actual priority set. If the return value is different from the
 * requested value, that means that the backend does not support priority
 * reassignment.
 *
 * While a blend mode is active (atma_gfx_layer_blend), the layer order is
 * inert on every backend: the hardware's blend mode fixes the U+L priority,
 * with sprites above. The setting is retained and applies again once the
 * blend mode is off.
 *
 * \param priority The numerical value indicating the ordering of the layers.
 *
 * \return The actual layer order set. Depending upon the backend, this may or
 * may not be what was requested.
 */
u8 atma_gfx_layer_order(u8 priority);

/**
 * \brief Open the frame, bracketing each render callback.
 *
 * The engine calls this every tick. Backends with a composited display use
 * it to batch register writes or sync with the retraces; on host it may be
 * a no-op.
 *
 * \return Liveness: nonzero when the backend has a display to draw into,
 *         zero when gfx startup failed. The engine calls it once before the
 *         loop starts and treats zero as "the run cannot render": it logs
 *         the backend's error line, tears down in reverse init order and
 *         returns nonzero from atma_run(), instead of looping invisibly
 *         forever. Within the loop the return value is ignored (a backend
 *         that rendered nothing every tick would be a backend bug).
 */
u8 atma_gfx_begin_frame(void);

/** \brief Close the frame opened by atma_gfx_begin_frame(). */
void atma_gfx_end_frame(void);

/**
 * \brief Fill Layer 2 with a palette index.
 *
 * Writes Layer 2, wherever the call comes from: on every backend this
 * is persistent memory the display keeps reading, so a fill in the
 * init callback survives all frames until overdrawn. Layer 2 is the
 * bitmap between the tilemap and the sprites in the display stack.
 *
 * \param color Palette index to fill with.
 */
void atma_gfx_clear(u8 color);

/**
 * \brief Fill one full-width scanline with a palette index.
 *
 * Cheap on every target; enough for gradients and raster bars. Like
 * atma_gfx_clear, writes persistent Layer 2 memory.
 *
 * \param y Scanline, 0..screen_h-1.
 * \param color Palette index to fill with.
 */
void atma_gfx_hline(u8 y, u8 color);

/**
 * \brief Set one entry of the shared palette.
 *
 * Every color the engine draws is an index into one shared table. Channels
 * arrive as ordinary 8-bit values and are quantized by the engine to the
 * Next's 9-bit RGB333 space (top 3 bits of red, 3 of green, 3 of blue), on
 * every backend: the host is not more capable than the Next, so the window
 * shows byte-for-byte what the hardware shows. Entry 0 is the
 * transparency key, and the engine owns it: init writes it once (black)
 * and this function refuses index 0 (logs, changes nothing), leaving 255
 * usable entries. Sprite pixels holding value 0 draw transparent on every
 * backend (alpha 0 on the host; the Next's sprite transparency index
 * register, written 0 in atma_gfx_init), and so do tilemap dot 0 and
 * cleared Layer 2 pixels. Layer 2 is the one keyed differently, and every
 * backend keys it the same way: on the Next its transparency is by colour
 * (NextReg 0x14, loaded from entry 0), and the host composite compares
 * the resolved colour against that same key. An entry that quantizes to
 * black (all three RGB333 levels zero) therefore draws transparent on
 * Layer 2 on every backend, not just index 0: that is the hardware's
 * rule, and opaque black is unreachable on Layer 2, so keep near-black
 * art at least one level above zero. Entry 0 stays reserved so the key
 * can never move: recoloring it would leave sprites and the tilemap
 * transparent (they key on the index) while every cleared Layer 2 pixel
 * turned opaque. Set the palette before drawing anything that depends on
 * it (call from the game's init callback).
 *
 * Entries are live state, not upload-time constants: changing one recolors
 * every drawn pixel that references the index, sprites included, on the
 * next frame, on every platform. Palette animation is therefore portable.
 *
 * \param index Palette slot, 1..255 (0 is refused: the transparency key).
 * \param r Red channel, 8-bit.
 * \param g Green channel, 8-bit.
 * \param b Blue channel, 8-bit.
 */
void atma_gfx_palette_set(u8 index, u8 r, u8 g, u8 b);

/** \brief Bytes in one 16x16 indexed sprite pattern. */
#define ATMA_PATTERN_BYTES (16 * 16)

/**
 * \brief Upload one 16x16 sprite pattern from indexed bytes.
 *
 * Exactly ATMA_PATTERN_BYTES values (one per pixel), each a palette index as
 * set with atma_gfx_palette_set(). Value 0 draws transparent. This is the
 * engine's native sprite atom (the Next's 16x16 hardware sprite); larger
 * images are a grid of patterns.
 *
 * \param pattern Pattern id to write.
 * \param pixels ATMA_PATTERN_BYTES palette indices, row-major.
 * \retval 0 Success.
 * \retval -1 Failure; the backend logs one line.
 */
int atma_gfx_pattern_set_indexed(u8 pattern, const u8 *pixels);

/**
 * \name Sprite attribute flags
 * \brief Backend-defined attribute bits passed to atma_gfx_sprite_set().
 * @{
 */
#define ATMA_SPR_MIRROR_X 0x08
#define ATMA_SPR_MIRROR_Y 0x04
/** 90 degrees clockwise, applied before mirroring. */
#define ATMA_SPR_ROTATE   0x02
/** @} */

/**
 * \name Hardware limits
 * \brief Limits every backend honours; the Next is the ceiling.
 *
 * ATMA_MAX_PATTERNS bounds engine pattern ids; on the Next, 8-bit patterns
 * cap at 64 (ATMA_MAX_PATTERNS_8BIT) and 4-bit at 128. Sprite slots are
 * capped at 64 too: the useful set on the Next (64 patterns, the
 * 64-per-scanline limit), even though the slot register itself addresses
 * 128. A backend must fail (return -1, log one line) rather than silently
 * drop an upload beyond what it stores.
 * @{
 */
#define ATMA_MAX_SPRITES  64
#define ATMA_MAX_PATTERNS 256
#define ATMA_MAX_PATTERNS_8BIT 64
/** @} */

/**
 * \brief Place a hardware sprite.
 *
 * \param slot Backend sprite index (the Next has 64 hardware sprites).
 * \param x Position in screen pixels; i16 allows partially off-screen
 *          placements. Backends decide clipping/coordinates off-screen.
 * \param y Position in screen pixels; see \p x.
 * \param pattern Which bitmap to show, in the backend's pattern/attribute
 *        table.
 * \param flags Backend-defined attribute bits (mirror, rotate, layer, ...);
 *        see the ATMA_SPR_* flags.
 */
void atma_gfx_sprite_set(u8 slot, i16 x, i16 y, u8 pattern, u8 flags);

/**
 * \brief Hide a hardware sprite.
 * \param slot Backend sprite index.
 */
void atma_gfx_sprite_hide(u8 slot);

/** \brief Set one Layer 2 pixel to a palette index.
 *
 *  Writes persistent Layer 2 memory, like clear/hline. Coordinates
 *  off-screen are clipped silently (the sprite_set guard convention).
 */
void atma_gfx_pixel(i16 x, i16 y, u8 color);

/** \brief Write a 1-bit mask rectangle in a single colour.
 *
 *  \param mask Row-major bits, MSB-left: bit 7 of the first byte is the
 *         top-left pixel, each row packed to ceil(w/8) bytes. This is the
 *         atma_font glyph format (font8x8.h:10-14), so font rows pass
 *         directly. Padding bits in a row's last byte are ignored.
 *  \param ink Palette index written where a bit is 1. Unlike blit, 0 is
 *         allowed here: this is the only way to erase through a shape.
 *  Bits that are 0 leave the Layer 2 pixel untouched. Clipped to the
 *  screen, like blit.
 */
void atma_gfx_mask(i16 x, i16 y, u8 w, u8 h, const u8 *mask, u8 ink);

/** \brief Write a rectangle of palette indices into Layer 2.
 *
 *  \param pixels Row-major indices, w*h entries. Index 0 means "skip":
 *         the Layer 2 pixel is left untouched, the same transparency
 *         convention sprites use (the ATMA_TILE_* entry flags above). Any
 *         other index overwrites.
 *  \param w, h  Rectangle size, up to 255 each; compose a full-width
 *         fill from hline.
 *  Rectangles are clipped to the screen; a wholly off-screen blit draws
 *  nothing.
 */
void atma_gfx_blit(i16 x, i16 y, u8 w, u8 h, const u8 *pixels);

/** \brief Draw one line of text in the engine font format.
 *
 *  Ink-only: glyph pixels are written, Layer 2 pixels are skipped,
 *  so text sits on whatever Layer 2 already shows. Characters
 *  outside the font's first..first+count range advance the pen without
 *  drawing. No newline handling: one call, one line, caller loops.
 *
 *  Text writes persistent Layer 2 memory: draw once from init for a
 *  fixed label, or from render() for a changing score. Redrawing over
 *  old text without erasing leaves ghost pixels; erase first with
 *  hline() rows of the backdrop index (blit itself can never write
 *  index 0: 0 always means skip).
 *
 *  The font is passed explicitly on every call, so any number of fonts
 *  coexist; each renders through its own w and h. Monospace by
 *  construction: every character advances the pen one cell width.
 *
 *  A NULL font, an out-of-range cell, or a count with no glyph array
 *  fails loudly: one atma_log and nothing is drawn. The 8-bit machine
 *  has no stack unwinding to lean on; a corrupt font must not become
 *  silent memory corruption.
 *
 *  \param font Font to draw with (format and limits above).
 *  \param x, y Screen position of the first glyph's top-left pixel.
 *  \param s NUL-terminated string; draw stops at the NUL.
 *  \param ink Palette index drawn for set bits.
 */
void atma_gfx_text(const atma_font *font, i16 x, i16 y, const char *s, u8 ink);

/**
 * \brief Upload one 8x8, 4bpp tile definition.
 *
 * Tile id 0 is the engine convention for the blank tile; it has no
 * reserved special status. Exactly ATMA_TILE_BYTES bytes are read:
 * eight rows of four bytes, top to bottom. Within each byte, the high
 * nibble is the left pixel and the low nibble is the right pixel.
 *
 * Pixel value 0 is transparent on every backend. On the ZX Next, the
 * engine writes NextReg 0x4C so pixel index 0 is the transparent
 * index, checked before the entry's palette offset joins the lookup:
 * dot 0 is transparent under every offset, and no other dot can reach
 * it. Other nonzero nibbles are 4-bit palette indices; the tilemap
 * entry's palette-offset nibble supplies the high 4 bits.
 *
 * atma_gfx_init() zeroes the engine-owned tile definitions and map.
 * Un-uploaded tiles are therefore blank: a cell referencing an
 * un-uploaded tile draws nothing, not garbage. Tile 0 begins
 * all-transparent, so the zeroed map shows nothing; upload your
 * blank there or leave it.
 *
 * \param tile Tile id, 0..255.
 * \param pixels ATMA_TILE_BYTES bytes, row-major, or NULL to fail.
 * \retval 0 Success.
 * \retval -1 Failure; the backend logs one line.
 */
int atma_gfx_tile_set(u8 tile, const u8 *pixels);

/**
 * \brief Write one tilemap cell.
 *
 * Coordinates are tilemap-local map-relative coordinates. (0,0) is the
 * map origin; the visible window's top-left cell sits at the current
 * scroll offset (atma_gfx_tilemap_scroll). The engine-owned 40x32 map
 * also includes a 4-cell ring around the visible 32x24 screen, with
 * ring coordinates from -4 through 35 and -4 through 27.
 *
 * The entry uses the encoding documented at the ATMA_TILE_* macros:
 * one u16, tile number in the low byte, attributes above. Entry 0 is
 * tile 0 with no attributes and is written normally; there is no
 * skip-on-zero behavior.
 *
 * The write is clipped silently to the 40x32 backing map; a wholly
 * out-of-map cell does nothing.
 *
 * With a world attached (atma_gfx_tilemap_world_set) this writes the
 * cached window directly: an overlay on top of the streamed world, and
 * the next camera repaint overwrites it. Useful for tile-HUDs and
 * transient marks that live in screen space.
 *
 * \param col Destination map column, map-cell coordinates.
 * \param row Destination map row, map-cell coordinates.
 * \param entry Tilemap entry: tile number with ATMA_TILE_* attributes.
 */
void atma_gfx_tilemap_cell(i16 col, i16 row, u16 entry);

/**
 * \brief Write a rectangular group of tilemap cells.
 *
 * \p entries is row-major: entries[row * w + col], col changing fastest.
 * Destination coordinates are map-relative coordinates, i16 allows the
 * ring and partially off-map rectangles to be used naturally.
 *
 * Clipping adjusts each row's start and visible width, but the source
 * stride remains the original \p w. This is a sub-rectangle of the
 * source, not a re-sliced rectangle. Writes clip to the 40x32 backing
 * map, not to the 32x24 visible screen.
 *
 * Entry 0 is a real cell containing tile 0 and attribute 0; it always
 * overwrites. A wholly out-of-map rectangle does nothing.
 *
 * With a world attached (atma_gfx_tilemap_world_set) this writes the
 * cached window directly, exactly like atma_gfx_tilemap_cell.
 *
 * \param col Destination left edge, in map-cell coordinates.
 * \param row Destination top edge, in map-cell coordinates.
 * \param w Source rectangle width in cells.
 * \param h Source rectangle height in cells.
 * \param entries Row-major tilemap entries, w*h values.
 */
void atma_gfx_tilemap_cells(i16 col, i16 row, u8 w, u8 h,
                            const u16 *entries);

/**
 * \brief Enable or disable the tilemap layer.
 *
 * The tilemap starts enabled at init, showing the fully transparent
 * zeroed map; this call exists for debugging and for games that want
 * the tilemap's fetch bandwidth back.
 *
 * \param on Nonzero enables the tilemap; zero disables it.
 */
void atma_gfx_tilemap_enable(u8 on);

/**
 * \brief Set the tilemap scroll offset.
 *
 * The visible core shows the map starting at map pixel (x, y); both
 * axes wrap. The call jumps the view immediately; scrolling is the
 * caller calling again with new offsets. There is no animation.
 *
 * The offsets reduce modulo the map surface (ATMA_TILEMAP_W * 8 by
 * ATMA_TILEMAP_H * 8), so every value, including negatives, lands on
 * the same position on every backend. Games never handle wrap.
 *
 * \param x, y Map pixel offsets, applied to the whole tilemap surface.
 *
 * \remark The visible 256x192 core shows the map region starting at
 *         map pixel (ATMA_TILEMAP_RING * 8 + x, ATMA_TILEMAP_RING * 8
 *         + y). The call is stateless from the game's perspective: set
 *         it any time; there is no batching, no flush, no per-frame
 *         obligation.
 *
 * \remark A world attached through atma_gfx_tilemap_world_set() owns
 *         the view: the request names an absolute camera position in
 *         world pixels and the camera lands on the containing cell
 *         (x/8, y/8). Sub-cell remainders are discarded (there is no
 *         sub-cell scroll in world mode) and positions off the map
 *         clamp at the world edge (the classic wrap does not apply),
 *         exactly like atma_gfx_tilemap_world_scroll.
 */
void atma_gfx_tilemap_scroll(i16 x, i16 y);

/**
 * \name Big tilemap world
 * \brief A map far larger than the 40x32 hardware window, streamed in.
 *
 * The world is plain game data: a row-major array of u16 entries in the
 * ATMA_TILE_* encoding, of whatever dimensions the game chooses (the
 * stride is passed at attach). The engine never copies it and never
 * frees it; a static array is the expected home.
 *
 * The hardware window becomes a cache of the 40x32 cell patch under the
 * camera. The camera moves in map-cell coordinates via
 * atma_gfx_tilemap_world_scroll(); atma's streaming keeps the patch the
 * hardware shows current, using its 4-cell ring as write headroom so
 * scroll stays smooth where the classic 40x32 map had to stop.
 *
 * Worlds are any dimensions the game chooses, within one envelope:
 * the camera is a byte (0..255), so worlds larger than 291x283 cells
 * have far-edge strips no camera position can display (the camera
 * pins at cell 255 and the window still shows through world cell
 * 290 x 282). Two practical notes: the map does not wrap, so reading
 * past any edge yields tile 0 (transparent); maps smaller than the
 * screen compose cleanly and the edges of the world show the
 * backdrop. And on the Next the array must live in flat CPU RAM (the
 * engine reads it through a pointer); a 64x64 world costs 8K, 128x128
 * costs 32K, anything larger wants banked storage, which a later
 * world extension will address.
 * @{
 */
/**
 * \brief Attach the big map and focus the camera.
 *
 * Repaints the whole hardware window from \p cells (policy C, the full
 * repaint), starting the visible core at world cell (\p cam_col,
 * \p cam_row). Safe outside a vsync window: the ring writes land in
 * clipped-off cells first, the visible-area writes do not.
 *
 * NULL detaches: scroll calls become no-ops and the window keeps
 * showing whatever was last streamed.
 *
 * \param cells Row-major world entries, w*h values, never NULL unless
 *        detaching.
 * \param w World width in cells (the array's row stride). The camera
 *        clamps to w - ATMA_TILEMAP_VISIBLE_W, capped at 255 (see the
 *        group note on world size).
 * \param h World height in cells; the camera clamps to
 *        h - ATMA_TILEMAP_VISIBLE_H the same way.
 * \param cam_col Camera column in world cells; clamped to the map.
 * \param cam_row Camera row in world cells; clamped to the map.
 */
void atma_gfx_tilemap_world_set(const u16 *cells, u16 w, u16 h,
                                u8 cam_col, u8 cam_row);

/**
 * \brief Move the camera to a new world cell.
 *
 * Both backends move the view immediately: the streamed edge lands in
 * the ring before the visible core crosses it, so the hardware scroll
 * shows the new position this frame, mid-display without tearing.
 * A diagonal step streams both edges the same way. While a world is
 * attached, atma_gfx_tilemap_scroll routes here, converting its
 * world-pixel position into the camera cell (see that function's
 * remark).
 *
 * \param cam_col Camera column in world cells; clamped to the map.
 * \param cam_row Camera row in world cells; clamped to the map.
 */
void atma_gfx_tilemap_world_scroll(u8 cam_col, u8 cam_row);

/** @} */

/**
 * \brief Survey this machine's display features, once.
 *
 * Returns a bitmask of ATMA_GFX_CAP_* bits. The value is fixed by the
 * machine, not by init state: callable at any time, stable for the
 * process lifetime, and orthogonal to atma_gfx_begin_frame() liveness
 * (a host whose window failed still reports a host's features; the run
 * simply ends before they matter).
 *
 * Branch once, at init, and cache the decision. The per-frame test of
 * the cached flag is free; what must never happen is calling caps()
 * inside draw code:
 *
 * \code
 * static u8 smoke_blended;
 * void on_init(void) {
 *     smoke_blended = (atma_gfx_caps() & ATMA_GFX_CAP_BLEND_BIAS) != 0;
 * }
 * \endcode
 *
 * Why a runtime survey: "the Next" is not one machine. Blend behaviour
 * changed at core 3.1.1, and one .nex runs on cores old and new plus
 * emulators of varying fidelity. The zxn backend reads the core version
 * (NR 0x01 major.minor, NR 0x0E sub) and sets the blend bits when the
 * version is 3.1.1 or later; the core registers are the only source of
 * truth, so a lagging emulator degrades onto the game's fallback path
 * by itself. The host backend's bits are a constant matching exactly
 * what its blend implementation does.
 *
 * This is the capability side of the cpu_speed contract: cpu_speed is a
 * request the hardware can silently absorb (an ignored request still
 * draws the right picture), while blend is a capability the game must
 * route around (an ignored blend draws the wrong picture). The engine
 * answers the question; the game picks its path.
 */
u32 atma_gfx_caps(void);

/**
 * \name Layer blend modes
 * \brief Values for atma_gfx_layer_blend().
 * @{
 */
#define ATMA_BLEND_OFF  0  /**< Layers compose normally (the init state). */
#define ATMA_BLEND_ADD  1  /**< Backdrop + Layer 2 per channel, clamp at 7. */
#define ATMA_BLEND_BIAS 2  /**< Add then subtract 5: level 5 neutral, shades both ways. */
/** @} */

/**
 * \brief Blend the backdrop layer (the tilemap) with Layer 2.
 *
 * Blend is layer-scoped hardware state, never a blit parameter: one call
 * sets the mode for the whole frame, and sprites draw above the blend
 * unaffected. The mode is sticky; call again any time to change it.
 *
 * Modes (ATMA_BLEND_*), per RGB channel on 3-bit levels (0-7):
 * - ADD: add the two layers, clamp at 7. Pure additive; lamps, flashes,
 *   glow.
 * - BIAS: add then subtract 5, clamp at 7. Level 5 is neutral, above
 *   lightens, below darkens; one layer that shades both ways.
 *
 * At a dot where either layer is transparent the other shows unchanged
 * (core 3.1.1 behaviour); where both are transparent the fallback colour
 * shows. The blend source is the tilemap on every backend. Both
 * behaviours are why palette entry 0 is engine-owned (see
 * atma_gfx_palette_set): the smoke-over-battlefield look blits plain art
 * and lets key colour 0 pass through.
 *
 * zxn: writes 0x15 bits 4-2 and selects the tilemap as blend source in
 * ULA control 0x68 bits 6-5. Only call a non-OFF mode after atma_gfx_caps()
 * reports the matching ATMA_GFX_CAP_BLEND_* bit: on an older core the
 * request logs and is ignored (the cpu_speed degrade pattern; the game's
 * init branch already routes around it).
 *
 * host: a CPU composite pass performing the same 3-bit add-clamp on the
 * quantized palette levels, so the window shows the zxn look, not SDL's
 * truer-color additive. Both cap bits are constants.
 */
void atma_gfx_layer_blend(u8 mode);

/** @} */

#endif
