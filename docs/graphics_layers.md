# atma's Graphical Layers Explained

`atma` provides five graphical layers to developers. Each layer has distinct
uses and properties.

`atma` takes its graphical layering from the ZX Spectrum Next. The following
definitions reflect that.

## ULA

The ZX Spectrum Next provides a layer that recreates classic ZX Spectrum
graphics and adds high-resolution, low-resolution, and expanded color modes.
The Next calls this layer the ULA.

In `atma` the ULA is an _engine-owned backdrop_. It exists so the composite
has a floor, the engine zeroes it at init and exposes no API.

The ULA layer dictates the screen geometry for the other layers. In `atma`,
we use the ULA resolution of 256x192 pixels.

TODO: We plan on exposing the ULA for backdrop graphics in the future.

## Layer 2

Layer 2 is the bitmap that the engine's write primitives (clear, hline, pixel,
blit, mask) change.

### Specifications

* *Resolution*: 256x192 pixels, over the standard ULA screen area.
* *Double Buffering*: The hardware supports double buffering for Layer 2.
  `atma` does not expose it yet.
* *Color Palette*: Pixels select colors from a 256-entry palette chosen from
  the 512-color system palette. The hardware holds two Layer 2 palettes.
  `atma` writes one shared table (see Default Ordering).
  - Layer 2 pixels are absolute indices. The palette-offset nibble is a
    tilemap attribute. It does not apply here.
* *Hardware Scrolling*: TODO

## Tilemap

A character-grid system that draws scrollable game maps using small 8x8 pixel
tiles. Unlike a full-screen bitmap, the tilemap stores a compact grid of tile
index numbers. The display builds the screen from them.

### Specifications

* *Color Depth*: Tiles use 4 bits per pixel (16 colors), or 32 bytes per 8x8
  tile.
* *Palettes and Offsets*: Tiles select colors from a 256-entry palette chosen
  from the 512-color system palette. Each tile includes a 4-bit palette
  offset that shifts its 16-color bank, letting tiles share shapes with
  different color schemes.
* *Per-Tile Transformations*: Each tile's attribute byte can mirror the tile
  horizontally, mirror it vertically, or rotate it by 90 degrees.
* *Scrolling*: The tilemap can scroll smoothly in single-pixel steps along
  the X and Y axes.
    * Two modes, one API shape each:
        - *Classic 40x32 map* (`atma_gfx_tilemap_scroll`): the visible core
        scrolls in single-pixel steps; offsets wrap modulo the 320x256 map
        surface. The 4-cell ring (`ATMA_TILEMAP_RING`) is blank headroom
        that keeps the visible core away from the map edges, so a scroll
        never shows one.
        - *Big world* (`atma_gfx_tilemap_world_set` / `atma_gfx_tilemap_world_scroll`):
            the game's own array, any dimensions, becomes the map; the 40x32
            hardware window turns into a cache of the patch under the camera.
            The camera moves in whole cells and clamps at the world edge; reads
            past the edge yield tile 0 (transparent), so map edges show the
            backdrop. A single-cell step streams the trailing column or row
            (64 or 80 bytes) into the ring headroom, mid-frame and tear-free;
            a diagonal step streams both, 144 bytes; attach and jumps (more
            than one cell on an axis) pay a full 2560-byte repaint. The camera
            is a byte: worlds past 291x283 cells have far-edge strips it can
            never reach. With a world attached, `atma_gfx_tilemap_scroll`
            names an absolute camera position in world pixels (the camera
            lands on the containing cell) instead of the hardware offset.

## Fallback

The fallback "layer" is really just a color. Where every layer above is
transparent, the fallback color appears. Init writes it black.

## Sprite Layer

The sprite layer is a graphics subsystem that draws and moves independent
objects on the screen. It is hardware accelerated on platforms where that is
possible.

### Specifications

* *Maximum Count*: `atma` exposes 64 sprite slots (`ATMA_MAX_SPRITES`). The
  Next's slot register addresses 128. The engine caps at 64, the useful set
  with the pattern and scanline limits.
* *Scanline Limit*: ZXN hardware displays at least 100 sprites on a single
  horizontal scanline (at 16x16). Some platforms may surpass this. Keep the
  sprite count on a scanline below 100.
* *Display Area*: The sprite canvas measures 320x256 pixels. This area covers
  the standard 256x192 ULA screen and extends 32 pixels into the border on
  every side.
* *Sprite Size*: Each standard sprite measures 16x16 pixels.
* *Color Depth*: Memory holds 64 patterns in 8-bit mode (256 colors), or 128
  patterns in 4-bit mode (16 colors). `atma` supports both
  (`ATMA_MAX_PATTERNS_8BIT` = 64, 4-bit cap 128).
* *Color Palette*: Each pixel selects a color from a 512-color palette.

### Sprite Transformations

The hardware can transform sprites without new pattern data:

* *Scaling*: A sprite can be stretched by 2x, 4x, or 8x along the horizontal
  and vertical axes.
* *Mirroring and Rotation*: A sprite can be flipped horizontally or vertically,
  and rotated by 90 degrees.
* *Composite Sprites*: You can link multiple sprites into one anchor sprite.
  When the anchor sprite moves, scales, or rotates, all linked sprites move
  together as one large object.

`atma` exposes mirroring (`ATMA_SPR_MIRROR_X`, `ATMA_SPR_MIRROR_Y`) and
rotation (`ATMA_SPR_ROTATE`). Scaling and composite sprites are hardware
features. The engine does not expose them.


# Default Ordering (How they fit together)

The compositor resolves every pixel separately, every frame. The first opaque
pixel from the top of the table wins. The table is a priority order, not a
paint order.

| Z-order | Layer | Key (transparency rule) |
| --- | --- | --- |
| 1 (top) | Sprites | index 0 |
| 2 | Layer 2 | resolved black (NR 0x14) |
| 3 | Tilemap | dot 0 (NR 0x4C) |
| 4 | ULA | zeroed by init, black |
| 5 (bottom) | Fallback (NR 0x4A) | black, written by init |

The hardware selects this order (NextReg 0x15, bits 4-2). atma pins this
arrangement at init. It is the only arrangement the API exposes.

> NOTE: Palette entry 0 is engine-owned. It is the transparency entry, and is
> common in every palette, keeping the transparency in your table stable.

# Re-ordering the layers

While there are technically five layers (as detailed above), only three of them
can be configured with different priority:

* (S) The sprite layer
* (U) The unified tilemap and ULA layer
* (L) Layer 2

`atma` supports all combinations of layer priority

* `ATMA_LAYER_PRIORITY_SLU` - Sprite → Layer 2 → Tilemap
* `ATMA_LAYER_PRIORITY_LSU` - Layer 2 → Sprite → Tilemap
* `ATMA_LAYER_PRIORITY_SUL` - Sprite → Tilemap → Layer 2
* `ATMA_LAYER_PRIORITY_LUS` - Layer 2 → Tilemap → Sprite
* `ATMA_LAYER_PRIORITY_USL` - Tilemap → Sprite → Layer 2
* `ATMA_LAYER_PRIORITY_ULS` - Tilemap → Layer 2 → Sprite

The default ordering is `ATMA_LAYER_PRIORITY_SLU`.

You can set the layer priority by calling `atma_gfx_layer_order()` with one
of the above priorities. It will return with the priority set.

> NOTE: Not all backends support layer priority. If the returned priority from
> `atma_gfx_layer_order()` is different than the one requested, it means that
> backend does not support that priority.


# Debugging

TODO
