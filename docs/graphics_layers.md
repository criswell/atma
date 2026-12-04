# atma's Graphical Layers Explained

`atma` provides five graphical layers to developers. Each layer has distinct
uses and properties.

`atma` takes its graphical layering from the ZX Spectrum Next. The following
definitions reflect that.

## ULA

The ZX Spectrum Next provides a layer that recreates classic ZX Spectrum
graphics and adds high-resolution, low-resolution, and expanded color modes.
This layer is called the ULA.

In `atma` the ULA is an _engine-owned backdrop_. It exists so the composite
has a floor, the engine zeroes it at init and exposes no API.

The ULA layer dictates the screen geometry for the other layers. In `atma`,
we use the ULA resolution of 256x192 pixels.

TODO: We plan on exposing the ULA for backdrop graphics in the future.

## Layer 2

Layer 2 is the bitmap that the engine's write primitives (clear, hline, pixel,
blit, mask) change.

### Display Specifications

* *Resolution*: 256x192 pixels, over the standard ULA screen area.
* *Double Buffering*: Layer 2 supports double buffering.
* *Color Palette*: Pixels select colors from a 256-entry palette chosen from
  the 512-color system palette. There can be two independent layer 2 palettes.
  - Layer 2 pixels are absolute indices.
* *Hardware Scrolling*: TODO

## Tilemap

A character-grid system that draws scrollable game maps using small 8x8 pixel
tiles. Unlike a full-screen bitmap, the screen is built from a compact grid
of tile index numbers.

### Display Specifications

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
  - The 4-cell ring (`ATMA_TILEMAP_RING`) surrounds the visible 32x24 and is
    what scroll uses to hide its seams.

## Fallback

The fallback "layer" is really just a color. Where every layer above is
transparent, the fallback color shows. Init writes it black.

## Sprite Layer

The sprite layer is a graphics subsystem that draws and moves up to 128
independent objects on the screen. It is hardware accelerated on platforms
where that is possible.

### Display Specifications

* *Maximum Count*: The system controls up to 128 sprites.
* *Scanline Limit*: ZXN hardware displays at least 100 sprites on a single
  horizontal scanline. While some platforms may surpass this, you should strive
  to keep this limit in your project.
* *Display Area*: The sprite canvas measures 320x256 pixels. This area covers
  the standard 256x192 ULA screen and extends 32 pixels into the border on
  every side.
* *Sprite Size*: Each standard sprite measures 16x16 pixels.
* *Color Depth*: Memory holds 64 patterns in 8-bit mode (256 colors).
* *Color Palette*: Each pixel selects a color from a 512-color palette.

### Sprite Transformations

`atma` can modify sprites without changing the pattern data in memory:

* *Scaling*: A sprite can be stretched by 2x, 4x, or 8x along the horizontal
  and vertical axes.
* *Mirroring and Rotation*: A sprite can be flipped horizontally or vertically,
  and rotated by 90 degrees.
* *Composite Sprites*: You can link multiple sprites into one anchor sprite.
  When the anchor sprite moves, scales, or rotates, all linked sprites move
  together as one large object.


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

# Re-ordering the layers (TODO)

The hardware supports six layer orderings (NextReg 0x15 bits 4-2). atma does
not expose them yet; see the stack section above for the default.

Planned: atma_gfx_layer_order() will select between a small set of orderings.
This section will document them, with the traps that each ordering carries for
text, sprites and blending.

# Debugging

TODO
