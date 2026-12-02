#!/usr/bin/env python3
"""Convert PNG art into C arrays the engine consumes on every platform.

Four jobs in one tool:

  - Sprite patterns: a PNG sliced into 16x16 cells, one byte per pixel
    holding a palette index from that image's table. Cells are the Next's
    native sprite atom; edge cells pad with index 0 (transparent);

  - Tiles: an 8x8 PNG becomes the tilemap's 8x8 4bpp atom (32 bytes: two
    pixels per byte, high nibble = left pixel), or a larger multiple-of-8
    tilesheet is sliced row-major into sequential tile ids. Pixel nibble
    0 is transparency (the tilemap hardware contract); nibbles 1..15
    index one shared 16-color table;

  - Spritesheets: --spritesheet sheet.json ingests an Aseprite/
    LibreSprite JSON descriptor ("hash" or "array" export) naming the
    input PNG, and slices each frame rect into 8x8 tiles in its own id
    range, in descriptor order -- a frame's tiles stay contiguous
    instead of interleaving with its sheet neighbors the way a plain
    whole-sheet slicing would. Tile mode only (it implies --tiles);
    frame rects must be unrotated multiples of 8, and the descriptor's
    meta.image must name the input PNG. With a derived palette,
    first-seen order follows the sheet's layout scan, so moving a
    frame in the sheet renumbers palette entries even when its colors
    do not change; an authored --palette pins them;

  - Palettes: --export-palette writes the derived table as a GIMP .gpl
    file (load it in PixiEditor or Aseprite so new art uses the same
    indices the build emits); --palette ingest pins the index mapping to
    an authored .gpl instead of first-seen order, and in tile mode emits
    every listed palette as a C row table ready for
    atma_gfx_palette_set() at an offset bank.

Usage:
  python3 tools/mkpats.py <image.png> <output-base>
  python3 tools/mkpats.py <image.png> <output-base> --tiles
  python3 tools/mkpats.py <image.png> <output-base> --export-palette out.gpl
  python3 tools/mkpats.py <dir> <output-dir> [--tiles] [--palette a.gpl ...]

Mode selection: a single input of exactly 8x8 defaults to tile mode;
anything else (including a directory input) defaults to pattern mode.
--tiles or --patterns overrides. Explicit flags exist because 16x16 is
genuinely ambiguous (one pattern or four tiles) and the old meaning must
keep winning.

Input and output: a single PNG writes <output-base>.h/.c (today's
behavior, byte-identical in derive-mode patterns). A directory input
treats <output-base> as a directory to create: pattern mode writes one
.h/.c pair per PNG inside it; tile mode writes one combined bank named
after the input directory (tiles/ -> <output-dir>/tiles.h/.c). Only
*.png directly in the directory converts (no recursion), in sorted file
name order.

Palette conventions (both modes): index 0 is transparency. Derive mode
gives entry 0 a marker color no real pixel matches so the transparent
slot stays visually distinct in the table. An authored .gpl must put its
transparent entry first (entry 0); with an authored file the tool emits
entry 0 exactly as authored, so keep it a color the art never paints
with. All colors are quantized to the Next's 9-bit RGB333 space (3 bits
red, 3 green, 3 blue; 512 colors) and expanded back to 8-bit components,
so the numbers are exactly what both the host window and the Next
hardware show.

Tile-mode palette discipline: one tilemap draws from one 16-color
palette, so every tile in one invocation shares it. When no --palette is
given and the PNGs' color sets differ, mkpats fails loudly and says how
to fix it (unify the art, or author a .gpl and pass it with --palette;
then every PNG must use only colors from that file). The union of opaque
colors is capped at 15, and every emitted tile-mode table is the full 16
entries one palette bank holds (black where the source is shorter).

Tile id stability: ids follow sorted file name order, then row-major
within each file (with --spritesheet: descriptor frame order, then
row-major within each frame). Adding, removing, or renaming a file
shifts every later id; the generated header maps id ranges to files so
the shift is visible. Hardcode ids only after the file set is final.

Byte value N in a pattern cell means "palette table row N". A game
uploads the table with atma_gfx_palette_set() at the same engine slots,
so cell bytes and tile nibbles are engine palette indices too.

Nothing here knows about SDL or z88dk: the same arrays compile for every
backend. Requires Python 3 only (hand-rolled PNG decoder -- RGB, RGBA
and indexed -- no imports beyond stdlib).
"""

import argparse
import json
import os
import re
import struct
import sys
import zlib

CELL = 16              # sprite pattern atom (the Next's native sprite size)
TILE = 8               # tilemap atom
TILE_BYTES = TILE * TILE // 2   # 32: 4bpp, two pixels per byte
TILE_COLORS = 16       # nibbles 0..15; 0 is transparency
PATTERN_COLORS = 256   # one byte per pixel; 0 is transparency


def die(msg):
    print(f"mkpats: {msg}", file=sys.stderr)
    sys.exit(1)


# ---------------------------------------------------------------------------
# PNG decoding (non-interlaced 8-bit RGB/RGBA, same as the original tool)
# ---------------------------------------------------------------------------

def read_png(path):
    """Decode a non-interlaced 8-bit RGB, RGBA or indexed PNG into
    (w, h, pixels).

    pixels is a flat list of (r, g, b, a) tuples, row-major.
    """
    try:
        data = open(path, "rb").read()
    except OSError as e:
        die(str(e))
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        die(f"{path}: not a PNG file")

    pos = 8
    idat = b""
    header = None
    plte = None
    trns = None
    while pos < len(data):
        length, ctype = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + length]
        if ctype == b"IHDR":
            header = struct.unpack(">IIBBBBB", body)
        elif ctype == b"IDAT":
            idat += body
        elif ctype == b"PLTE":
            plte = body
        elif ctype == b"tRNS":
            trns = body
        elif ctype == b"IEND":
            break
        pos += 12 + length

    if header is None:
        die(f"{path}: missing IHDR")
    w, h, depth, ctype, _comp, _filt, interlace = header
    if depth != 8:
        die(f"{path}: bit depth {depth} not supported (want 8)")
    if interlace:
        die(f"{path}: interlaced PNGs not supported")
    if ctype == 6:
        bpp = 4
    elif ctype == 2:
        bpp = 3
    elif ctype == 3:
        if plte is None or len(plte) % 3 or len(plte) > 256 * 3:
            die(f"{path}: indexed PNG without a valid PLTE chunk")
        if trns is not None and len(trns) > len(plte) // 3:
            die(f"{path}: tRNS chunk longer than the palette")
        bpp = 1
    else:
        die(f"{path}: color type {ctype} not supported "
            "(want RGB, RGBA or indexed)")
    if w < 1 or h < 1:
        die(f"{path}: empty image")

    try:
        raw = zlib.decompress(idat)
    except zlib.error as e:
        die(f"{path}: bad image data ({e})")
    stride = w * bpp
    if len(raw) != (stride + 1) * h:
        die(f"{path}: truncated image data")

    def paeth(a, b, c):
        p = a + b - c
        pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
        if pa <= pb and pa <= pc:
            return a
        if pb <= pc:
            return b
        return c

    rows, prev = [], bytearray(stride)
    o = 0
    for _y in range(h):
        ftype = raw[o]
        o += 1
        line = bytearray(raw[o:o + stride])
        o += stride
        for x in range(stride):
            a = line[x - bpp] if x >= bpp else 0
            b = prev[x]
            c = prev[x - bpp] if x >= bpp else 0
            if ftype == 1:
                line[x] = (line[x] + a) & 255
            elif ftype == 2:
                line[x] = (line[x] + b) & 255
            elif ftype == 3:
                line[x] = (line[x] + (a + b) // 2) & 255
            elif ftype == 4:
                line[x] = (line[x] + paeth(a, b, c)) & 255
        rows.append(bytes(line))
        prev = line

    pixels = []
    if ctype == 3:
        plte_colors = [tuple(plte[i:i + 3]) for i in range(0, len(plte), 3)]
        n_trns = len(trns) if trns else 0
        for line in rows:
            for idx in line:
                if idx >= len(plte_colors):
                    die(f"{path}: palette index {idx} outside the PLTE "
                        "chunk")
                r, g, b = plte_colors[idx]
                alpha = trns[idx] if idx < n_trns else 255
                pixels.append((r, g, b, alpha))
    else:
        for line in rows:
            for x in range(0, stride, bpp):
                px = line[x:x + bpp]
                alpha = px[3] if bpp == 4 else 255
                pixels.append((px[0], px[1], px[2], alpha))
    return w, h, pixels


def to_rgb333(r, g, b):
    """Quantize to the Next's 9-bit RGB333 space (3/3/3), expanded back to
    8-bit components."""
    return (r >> 5) * 255 // 7, (g >> 5) * 255 // 7, (b >> 5) * 255 // 7


def byte333(r, g, b):
    """A color's 8-bit RRRGGGBB form (the top bits of each channel)."""
    return ((r >> 5) << 5) | ((g >> 5) << 2) | (b >> 6)


# ---------------------------------------------------------------------------
# GIMP palette (.gpl) files: the editor interchange format
# ---------------------------------------------------------------------------

def parse_gpl(path):
    """Parse a GIMP palette file into a list of (r, g, b) 24-bit tuples.

    Line order IS index order: entry 0 must be the transparent entry
    (checked by the caller against mode rules).
    """
    try:
        text = open(path, encoding="utf-8").read()
    except OSError as e:
        die(str(e))
    except UnicodeDecodeError:
        die(f"{path}: not UTF-8 text (is it really a .gpl file?)")
    lines = text.splitlines()
    if not lines or lines[0].strip() != "GIMP Palette":
        die(f"{path}: missing 'GIMP Palette' header (not a .gpl file?)")
    colors = []
    for lineno, line in enumerate(lines[1:], 2):
        s = line.strip()
        if not s or s.startswith("#") or s.startswith("Name:") \
                or s.startswith("Columns:"):
            continue
        parts = s.split()
        if len(parts) < 3:
            die(f"{path}: line {lineno}: want 'r g b name'")
        try:
            r, g, b = int(parts[0]), int(parts[1]), int(parts[2])
        except ValueError:
            die(f"{path}: line {lineno}: '{parts[0]} {parts[1]} {parts[2]}'"
                " is not three integers")
        if not all(0 <= v <= 255 for v in (r, g, b)):
            die(f"{path}: line {lineno}: {r} {g} {b} out of 0..255")
        colors.append((r, g, b))
    if not colors:
        die(f"{path}: no colors")
    return colors


def write_gpl(path, name, rows):
    """Write palette rows [(r, g, b)] as a GIMP palette file.

    rows carry already-quantized RGB333-expanded values, so the palette
    an editor loads is exactly the palette the build ships.
    """
    with open(path, "w") as f:
        f.write("GIMP Palette\n")
        f.write(f"Name: {name}\n")
        f.write("Columns: 16\n#\n")
        for i, (r, g, b) in enumerate(rows):
            f.write(f"{r:3d} {g:3d} {b:3d}    c{i:02d} "
                    f"#{r:02X}{g:02X}{b:02X}\n")


# ---------------------------------------------------------------------------
# Aseprite/LibreSprite spritesheet JSON descriptors
# ---------------------------------------------------------------------------

def parse_spritesheet(json_path, png_path):
    """Parse an Aseprite-style spritesheet descriptor into frame rects.

    Both export shapes are accepted: "JSON hash" (frames is an object
    keyed by frame name) and "JSON array" (frames is a list with
    "filename" fields). Returns [(name, x, y, w, h)] in authored order --
    the order the exporter wrote is the animation order, and it becomes
    tile id order. Bounds are checked by the caller against the image.
    """
    try:
        with open(json_path, encoding="utf-8") as f:
            doc = json.load(f)
    except OSError as e:
        die(str(e))
    except UnicodeDecodeError:
        die(f"{json_path}: not UTF-8 text (is it really a .json file?)")
    except json.JSONDecodeError as e:
        die(f"{json_path}: bad JSON ({e})")

    if not isinstance(doc, dict) or "frames" not in doc:
        die(f'{json_path}: missing "frames" (not an Aseprite spritesheet '
            "descriptor?)")
    raw = doc["frames"]
    if isinstance(raw, dict):
        entries = list(raw.items())
    elif isinstance(raw, list):
        entries = []
        for i, frame in enumerate(raw):
            if not isinstance(frame, dict) or "filename" not in frame:
                die(f'{json_path}: frames[{i}] has no "filename"')
            entries.append((str(frame["filename"]), frame))
    else:
        die(f'{json_path}: "frames" is neither an object nor an array')

    meta = doc.get("meta")
    image = meta.get("image") if isinstance(meta, dict) else None
    if not isinstance(image, str) or not image:
        die(f'{json_path}: missing "meta.image" (which PNG does this '
            "descriptor describe?)")
    if os.path.basename(image) != os.path.basename(png_path):
        die(f'{json_path}: meta.image names "{image}", not "{png_path}"')

    rects = []
    for name, frame in entries:
        fr = frame.get("frame") if isinstance(frame, dict) else None
        if not isinstance(fr, dict):
            die(f'{json_path}: frame "{name}" has no "frame" rect')
        x, y, w, h = (fr.get(k) for k in ("x", "y", "w", "h"))
        if not all(isinstance(v, int) and not isinstance(v, bool)
                   for v in (x, y, w, h)):
            die(f'{json_path}: frame "{name}": "frame" wants integer '
                "x, y, w, h")
        if w < 1 or h < 1:
            die(f'{json_path}: frame "{name}": empty rect')
        if isinstance(frame, dict) and frame.get("rotated"):
            die(f'{json_path}: frame "{name}" is rotated; rotated frames '
                "are not supported")
        rects.append((name, x, y, w, h))
    if not rects:
        die(f"{json_path}: no frames")
    return rects


# ---------------------------------------------------------------------------
# Palette construction
# ---------------------------------------------------------------------------

def derive_palette(pixels, png, max_colors):
    """First-seen opaque RGB333 colors after entry 0 (the original tool's
    rule). Returns (palette rows, index_of)."""
    palette = [None]  # entry 0 placeholder; the marker color is chosen later
    index_of = {}
    for r, g, b, alpha in pixels:
        if alpha < 128:
            continue
        key = to_rgb333(r, g, b)
        if key not in index_of:
            if len(palette) >= max_colors:
                die(f"{png}: more than {max_colors - 1} colors after RGB333 "
                    "quantization; simplify the art")
            index_of[key] = len(palette)
            palette.append((len(palette), *key))
    return palette, index_of


def make_mapper_derive(index_of):
    """Pixel -> index for derive mode: match on the RGB333 form."""
    def mapper(r, g, b, alpha):
        if alpha < 128:
            return 0
        return index_of[to_rgb333(r, g, b)]
    return mapper


def make_mapper_fixed(colors24, png, gpl_name):
    """Pixel -> index for authored-palette mode: exact 24-bit match.

    Entry 0 is transparency by convention; an opaque pixel painted with
    its color is rejected (silently mapping it to transparent would hide
    the mistake in the art). Off-palette colors name the nearest entry so
    the fix is obvious (editors sometimes shift a channel by one).
    """
    index24 = {c: i for i, c in enumerate(colors24)}
    entries333 = [to_rgb333(*c) for c in colors24]

    def mapper(r, g, b, alpha):
        if alpha < 128:
            return 0
        idx = index24.get((r, g, b))
        if idx is not None:
            if idx == 0:
                die(f"{png}: pixel color #{r:02X}{g:02X}{b:02X} matches "
                    f"{gpl_name} entry 0, which is transparency; entry 0 "
                    "must be a color the art never paints with")
            return idx
        # Not an exact match: quantize and look for a RGB333 collision
        # (the art color and the palette entry display identically).
        key = to_rgb333(r, g, b)
        for i, e333 in enumerate(entries333):
            if e333 == key and i != 0:
                return i
        near = min(range(1, len(entries333)),
                   key=lambda i: sum((a - c) ** 2 for a, c in
                                     zip(entries333[i], key)),
                   default=None)
        hint = (f" (nearest: index {near} #{colors24[near][0]:02X}"
                f"{colors24[near][1]:02X}{colors24[near][2]:02X})"
                if near is not None else "")
        die(f"{png}: color #{r:02X}{g:02X}{b:02X} is not in {gpl_name}"
            f"{hint}. Paint with the palette loaded from {gpl_name}, or "
            "update the file")
    return mapper


def marker_row(palette):
    """Entry 0's marker color: an 8-bit RRRGGGBB form no real entry's
    color shares, expanded back to the RGB333 color it names."""
    used = {byte333(r, g, b) for _i, r, g, b in palette[1:]}
    marker = next((c for c in range(256) if c not in used), None)
    if marker is None:
        die("every 8-bit color value used; no unique transparent marker "
            "exists, simplify the art")
    # Expand the marker byte to the RGB333 color it names (blue LSB 0).
    mr, mg, mb = (marker >> 5) & 7, (marker >> 2) & 7, (marker & 3) << 1
    return (0, mr * 255 // 7, mg * 255 // 7, mb * 255 // 7)


def fill16(palette):
    """Pad a derive-mode tile palette to the full 16 tilemap entries:
    entry 0 gets the marker color, the tail gets black rows."""
    rows = list(palette)
    rows[0] = marker_row(rows)
    while len(rows) < TILE_COLORS:
        rows.append((len(rows), 0, 0, 0))
    return rows


def fixed_palette_rows(colors24, pad_to=None):
    """Authored palette -> C table rows {index, r, g, b} (RGB333-expanded),
    plus an RGB333 collision notice list. Collisions against entry 0 are
    skipped (padded/transparent rows are black by design)."""
    rows, collisions, seen = [], [], {}
    for i, (r, g, b) in enumerate(colors24):
        key = to_rgb333(r, g, b)
        if key in seen:
            collisions.append((seen[key], i))
        else:
            seen[key] = i
        rows.append((i, *key))
    if pad_to:
        while len(rows) < pad_to:
            rows.append((len(rows), 0, 0, 0))
    return rows, [c for c in collisions if c[0] != 0 and c[1] != 0]


# ---------------------------------------------------------------------------
# Slicing
# ---------------------------------------------------------------------------

def slice_patterns(w, h, pixels, mapper):
    """Slice into 16x16 cell patterns, row-major, edge cells padded with
    transparency. Returns (cells, cols, rows_n)."""
    cols = (w + CELL - 1) // CELL
    rows_n = (h + CELL - 1) // CELL
    cells = []
    for cr in range(rows_n):
        for cc in range(cols):
            cell = [0] * (CELL * CELL)
            for y in range(CELL):
                iy = cr * CELL + y
                if iy >= h:
                    break
                for x in range(CELL):
                    ix = cc * CELL + x
                    if ix < w:
                        pr, pg, pb_, pa = pixels[iy * w + ix]
                        cell[y * CELL + x] = mapper(pr, pg, pb_, pa)
            cells.append(cell)
    return cells, cols, rows_n


def slice_tiles_region(w, h, pixels, mapper, png, label, rx, ry, rw, rh):
    """Slice one rect region into 8x8 4bpp tiles, row-major. The region
    must be exact multiples of 8 (a partial tile has no hardware
    meaning) and sit inside the image. Each tile is 32 bytes: per row,
    four bytes of (high nibble = left pixel, low nibble = right)."""
    if rx < 0 or ry < 0 or rx + rw > w or ry + rh > h:
        die(f'{png}: region "{label}" ({rx}, {ry}, {rw}, {rh}) falls '
            f"outside the image")
    if rw % TILE or rh % TILE:
        die(f'{png}: frame "{label}" is {rw}x{rh}, not a multiple of '
            f"{TILE} in either dimension; spritesheet slicing makes whole "
            f"{TILE}x{TILE} tiles only")
    tiles = []
    for tr in range(rh // TILE):
        for tc in range(rw // TILE):
            tile = []
            for y in range(TILE):
                for xb in range(TILE // 2):
                    hi = mapper(
                        *pixels[(ry + tr * TILE + y) * w
                                + rx + tc * TILE + xb * 2])
                    lo = mapper(
                        *pixels[(ry + tr * TILE + y) * w
                                + rx + tc * TILE + xb * 2 + 1])
                    tile.append((hi << 4) | lo)
            tiles.append(tile)
    return tiles


def slice_tiles(w, h, pixels, mapper, png):
    """Slice the whole image into 8x8 4bpp tiles, row-major. Dimensions
    must be exact multiples of 8 (a partial tile has no hardware
    meaning; unlike patterns there is no padding)."""
    if w % TILE or h % TILE:
        die(f"{png}: {w}x{h} is not a multiple of {TILE} in either "
            f"dimension; tile mode slices whole {TILE}x{TILE} tiles only")
    return slice_tiles_region(w, h, pixels, mapper, png, png, 0, 0, w, h)


def tile_slices(png, w, h, pixels, mapper, frames):
    """Slice one PNG into (label, tiles) pairs: one per spritesheet frame
    when frames is given, else the whole image as a single entry."""
    if frames is None:
        return [(os.path.basename(png),
                 slice_tiles(w, h, pixels, mapper, png))]
    return [(name, slice_tiles_region(w, h, pixels, mapper, png, name,
                                      x, y, fw, fh))
            for name, x, y, fw, fh in frames]


# ---------------------------------------------------------------------------
# Output
# ---------------------------------------------------------------------------

def c_ident(stem):
    """C identifier from a file name: letters, digits, underscore, not
    starting with a digit. Anything else becomes an underscore."""
    ident = re.sub(r"\W", "_", stem)
    if not ident:
        return "_"
    if ident[0].isdigit():
        ident = "_" + ident
    return ident


def write_c_pair(h_path, c_path, png_label, h_text, c_text):
    with open(h_path, "w") as f:
        f.write(h_text)
    with open(c_path, "w") as f:
        f.write(c_text)
    print(f"{png_label}: -> {h_path}, {c_path}")


def pattern_c_pair(out_base, png, ident, top_extra, palette_entry0,
                   palette_rows, cells, cols, rows_n):
    """The shared pattern-mode C template. Derive and authored modes
    differ only in two comment fragments:

      top_extra: continuation of the top "do not edit" comment after
        "instead." (derive: nothing; authored: the pinning note);

      palette_entry0: the sentence after "components." describing
        entry 0 (derive: the marker explanation; authored: the short
        form).

    Everything else, including the exact byte layout of both files,
    is shared and matches the original tool's output."""
    stem = os.path.basename(out_base)
    guard = ident.upper() + "_H"

    h_text = f"""/* Generated by tools/mkpats.py from {png}; do not edit by hand.
 * Rerun the tool after changing the source image instead.{top_extra} */

#ifndef {guard}
#define {guard}

/* Palette rows {{index, r, g, b}}: Next RGB333 values expanded to 8-bit
 * components.{palette_entry0} */
#define {ident.upper()}_PALETTE_N {len(palette_rows)}
extern const unsigned char {ident}_palette[{ident.upper()}_PALETTE_N][4];

/* The image as {len(cells)} cell(s) of {CELL}x{CELL} palette indexes
 * ({cols} column(s) x {rows_n} row(s), row-major), padded with index 0
 * where the image doesn't fill a cell. */
#define {ident.upper()}_CELLS {len(cells)}
#define {ident.upper()}_COLS {cols}
#define {ident.upper()}_ROWS {rows_n}
extern const unsigned char {ident}_cells[{ident.upper()}_CELLS][{CELL} * {CELL}];

#endif
"""

    c_text = f"""/* Generated by tools/mkpats.py from {png}; do not edit by hand. */

#include "{stem}.h"

const unsigned char {ident}_palette[{ident.upper()}_PALETTE_N][4] = {{
"""
    for idx, r, g, b in palette_rows:
        c_text += f"    {{ {idx}, {r}, {g}, {b} }},\n"
    c_text += "};\n\n"
    c_text += (f"const unsigned char {ident}_cells[{ident.upper()}_CELLS]"
               f"[{CELL} * {CELL}] = {{\n")
    for cell in cells:
        c_text += "    {\n"
        for y in range(CELL):
            row = cell[y * CELL:(y + 1) * CELL]
            c_text += "        " + ", ".join(str(v) for v in row) + ",\n"
        c_text += "    },\n"
    c_text += "};\n"
    return h_text, c_text


def emit_pattern(out_base, png, w, h, palette, cells, cols, rows_n):
    """The original tool's output shape, unchanged."""
    ident = c_ident(os.path.basename(out_base))
    palette_rows = list(palette)
    palette_rows[0] = marker_row(palette)
    h_text, c_text = pattern_c_pair(
        out_base, png, ident, "",
        " Entry 0 is the transparent color; its RGB is a marker the\n"
        " * generator picks to keep the transparent slot visually distinct\n"
        " * (nothing matches on it at run time: transparency is by index).",
        palette_rows, cells, cols, rows_n)
    write_c_pair(out_base + ".h", out_base + ".c", png, h_text, c_text)
    print(f"{png}: {w}x{h}, {len(palette_rows)} palette entries "
          f"(incl. transparent), {len(cells)} cell(s) -> "
          f"{out_base}.h, {out_base}.c")


def emit_pattern_fixed(out_base, png, w, h, ident, palette_rows, cells, cols,
                       rows_n, gpl_name):
    """Pattern output with an authored table: the original shape, but the
    palette rows come from the .gpl (entry 0 emitted as authored)."""
    h_text, c_text = pattern_c_pair(
        out_base, png, ident,
        f" Palette\n * indices are pinned by the authored {gpl_name}"
        f" (entry 0 is\n * transparency by convention: keep it a color"
        f" the art never uses)",
        " Entry 0 is the transparent color",
        palette_rows, cells, cols, rows_n)
    h_path, c_path = out_base + ".h", out_base + ".c"
    write_c_pair(h_path, c_path, png, h_text, c_text)
    print(f"{png}: {w}x{h}, {len(palette_rows)} palette entries "
          f"(from {gpl_name}), {len(cells)} cell(s) -> {h_path}, {c_path}")


def emit_tiles(out_dir, ident, source_label, per_file, tables, n_colors,
               order_note=None):
    """Tile mode output: one bank of 8x8 4bpp tiles plus palette tables.

    per_file: [(source name, tiles)] in id order, for the provenance
    comment. tables: [(c name, comment, rows)] palette tables to emit.
    order_note: the sentence documenting what determines tile ids
    (default: the sorted-file-name rule).
    """
    if order_note is None:
        order_note = ("Tile ids follow sorted file name order, then "
                      "row-major\n * within each file; adding, removing, "
                      "or renaming files shifts every\n * later id.")
    os.makedirs(out_dir, exist_ok=True)
    guard = ident.upper() + "_H"
    tiles = [t for _name, ts in per_file for t in ts]
    count = len(tiles)
    h_path = os.path.join(out_dir, f"{ident}.h")
    c_path = os.path.join(out_dir, f"{ident}.c")

    # Provenance: tile id ranges per source file, so an id shift caused by
    # adding or removing a file is visible without re-deriving it.
    provenance, first = [], 0
    for name, ts in per_file:
        last = first + len(ts) - 1
        provenance.append(f" * Tiles {first}-{last}: {name}"
                          if len(ts) > 1
                          else f" * Tile {first}: {name}")
        first = last + 1

    if count == 1:
        tile_decl = f"extern const unsigned char {ident}_tile[{TILE_BYTES}];"
    else:
        tile_decl = (f"#define {ident.upper()}_TILE_COUNT {count}\n"
                     f"extern const unsigned char {ident}_tiles"
                     f"[{ident.upper()}_TILE_COUNT][{TILE_BYTES}];")

    h_text = f"""/* Generated by tools/mkpats.py from {source_label}; do not edit
 * by hand. Rerun the tool after changing the source image(s) instead.
 *
 * Tile bank: {TILE}x{TILE}, 4bpp (two pixels per byte, high nibble =
 * left pixel), one tile = {TILE_BYTES} bytes (ATMA_TILE_BYTES). Nibble 0
 * is transparency; nibbles 1..{TILE_COLORS - 1} index the palette
 * table(s) below. {order_note}
 *
{chr(10).join(provenance)}
 */

#ifndef {guard}
#define {guard}

{tile_decl}

"""
    for name, comment, rows in tables:
        h_text += (f"/* {comment} */\n"
                   f"#define {name.upper()}_N {len(rows)}\n"
                   f"extern const unsigned char {name}[{name.upper()}_N][4];\n\n")
    h_text += "#endif\n"

    c_text = (f"/* Generated by tools/mkpats.py from {source_label}; "
              f"do not edit by hand. */\n\n"
              f"#include \"{ident}.h\"\n\n")
    if count == 1:
        c_text += f"const unsigned char {ident}_tile[{TILE_BYTES}] = {{\n"
        for y in range(TILE):
            row = tiles[0][y * 4:(y + 1) * 4]
            c_text += "    " + ", ".join(str(v) for v in row) + ",\n"
        c_text += "};\n\n"
    else:
        c_text += (f"const unsigned char {ident}_tiles"
                   f"[{ident.upper()}_TILE_COUNT][{TILE_BYTES}] = {{\n")
        for tile in tiles:
            c_text += "    {\n"
            for y in range(TILE):
                row = tile[y * 4:(y + 1) * 4]
                c_text += "        " + ", ".join(str(v) for v in row) + ",\n"
            c_text += "    },\n"
        c_text += "};\n\n"

    for name, _comment, rows in tables:
        c_text += f"const unsigned char {name}[{name.upper()}_N][4] = {{\n"
        for idx, r, g, b in rows:
            c_text += f"    {{ {idx}, {r}, {g}, {b} }},\n"
        c_text += "};\n\n"
    c_text = c_text.rstrip("\n") + "\n"

    write_c_pair(h_path, c_path,
                 f"{source_label} ({count} tile(s), {n_colors} color(s))",
                 h_text, c_text)


# ---------------------------------------------------------------------------
# Drivers
# ---------------------------------------------------------------------------

def run_pattern(pngs, out_base, palette_files, export_path, single):
    """Pattern mode: per-PNG .h/.c pairs (single input: today's behavior)."""
    fixed = None
    if palette_files:
        if len(palette_files) > 1:
            die("--palette may be given once in pattern mode (each PNG "
                "gets its own table)")
        fixed = parse_gpl(palette_files[0])
        if len(fixed) > PATTERN_COLORS:
            die(f"{palette_files[0]}: {len(fixed)} entries; pattern mode "
                f"holds at most {PATTERN_COLORS - 1} colors + transparent")
        if export_path is not None:
            die("--export-palette is redundant when --palette already "
                "provides the table")

    out_dir = None
    if not single:
        out_dir = out_base
        os.makedirs(out_dir, exist_ok=True)

    for png in pngs:
        w, h, pixels = read_png(png)
        if single:
            base, ident = out_base, c_ident(os.path.basename(out_base))
        else:
            stem = os.path.splitext(os.path.basename(png))[0]
            base, ident = os.path.join(out_dir, stem), c_ident(stem)

        if fixed:
            rows, collisions = fixed_palette_rows(fixed)
            for a, b in collisions:
                print(f"note: {png}: {palette_files[0]} entries {a} and {b} "
                      f"quantize to the same RGB333 color and will display "
                      "identically", file=sys.stderr)
            cells, cols, rows_n = slice_patterns(
                w, h, pixels, make_mapper_fixed(fixed, png,
                                                palette_files[0]))
            emit_pattern_fixed(base, png, w, h, ident, rows, cells, cols,
                               rows_n, palette_files[0])
        else:
            palette, index_of = derive_palette(pixels, png, PATTERN_COLORS)
            cells, cols, rows_n = slice_patterns(
                w, h, pixels, make_mapper_derive(index_of))
            emit_pattern(base, png, w, h, palette, cells, cols, rows_n)
            if export_path is not None:
                if single:
                    path = out_base + ".gpl"
                else:
                    stem = os.path.splitext(os.path.basename(png))[0]
                    path = os.path.join(out_dir, stem + ".gpl")
                rows = list(palette)
                rows[0] = marker_row(palette)
                write_gpl(path, os.path.splitext(os.path.basename(path))[0],
                          [r[1:] for r in rows])
                print(f"{png}: palette ({len(palette)} entries) -> {path}")


def check_tile_palette_agreement(data):
    """Tile mode's loud failure: one tilemap draws from one 16-color
    palette, so every PNG in the batch must share one color set."""
    sets = [(png, {to_rgb333(r, g, b) for r, g, b, a in pixels if a >= 128})
            for png, _w, _h, pixels in data]
    first_png, first_set = sets[0]

    def hexes(keys):
        shown = ", ".join(f"#{k[0]:02X}{k[1]:02X}{k[2]:02X}" for k in keys[:4])
        return shown + (", ..." if len(keys) > 4 else "")

    for png, s in sets[1:]:
        if s == first_set:
            continue
        msg = ("tile mode: PNG palettes differ; one tilemap draws from one "
               "16-color palette, so every tile in the batch must share it\n"
               f"  {first_png}: {len(first_set)} opaque color(s)\n"
               f"  {png}: {len(s)} opaque color(s)")
        extra = sorted(s - first_set)
        missing = sorted(first_set - s)
        if extra:
            msg += (f"\n  colors in {png} but not in {first_png}: "
                    f"{hexes(extra)}")
        if missing:
            msg += (f"\n  colors in {first_png} but not in {png}: "
                    f"{hexes(missing)}")
        msg += ("\n  Fix: unify the art on one palette, or author a "
                "16-entry .gpl (transparent entry first) and pass it with "
                "--palette")
        die(msg)


def run_tiles(pngs, out_base, palette_files, export_path, dir_name=None,
              spritesheet=None):
    """Tile mode: one shared 16-color table, one bank of 8x8 4bpp tiles."""
    if palette_files and export_path is not None:
        die("--export-palette is redundant when --palette already "
            "provides the table")

    frames = None
    order_note = None
    if spritesheet is not None:
        frames = parse_spritesheet(spritesheet, pngs[0])
        order_note = ("Tile ids follow descriptor frame order, then "
                      "row-major\n * within each frame; adding, removing, "
                      "or reordering frames shifts\n * every later id.")

    if dir_name is not None:
        # Directory input: one combined bank named after the directory,
        # written into the output directory.
        name = os.path.basename(os.path.normpath(dir_name))
        ident = c_ident(name)
        out_dir = out_base
        source_label = f"directory {name}/ ({len(pngs)} file(s))"
    else:
        # Single PNG: file semantics, <out-base>.h/.c.
        ident = c_ident(os.path.basename(out_base))
        out_dir = os.path.dirname(out_base) or "."
        source_label = pngs[0]
        if spritesheet is not None:
            source_label += f" + {os.path.basename(spritesheet)}"

    if palette_files:
        # Authored palettes: the first validates the art and becomes the
        # master table; the rest are variants for offset banks.
        palettes = []
        for p in palette_files:
            colors = parse_gpl(p)
            if len(colors) > TILE_COLORS:
                die(f"{p}: {len(colors)} entries; one tilemap palette "
                    f"holds at most {TILE_COLORS - 1} colors + transparent "
                    "(entry 0)")
            palettes.append((os.path.splitext(os.path.basename(p))[0],
                             colors))

        master_stem = palettes[0][0]
        rows, collisions = fixed_palette_rows(palettes[0][1],
                                              pad_to=TILE_COLORS)
        for a, b in collisions:
            print(f"note: {palette_files[0]}: entries {a} and {b} quantize "
                  "to the same RGB333 color and will display identically",
                  file=sys.stderr)

        per_file = []
        for png in pngs:
            w, h, pixels = read_png(png)
            per_file.extend(tile_slices(png, w, h, pixels,
                                        make_mapper_fixed(palettes[0][1],
                                                          png,
                                                          palette_files[0]),
                                        frames))

        tables = [(
            f"{ident}_palette",
            f"Master palette from {master_stem}.gpl; the art is validated "
            "against it. Rows are Next RGB333 values expanded to 8-bit "
            "components; entry 0 is transparency (tile nibble 0), emitted "
            "as authored. Padded to the full 16 entries with black.",
            rows)]
        for stem, colors in palettes[1:]:
            vrows, _ = fixed_palette_rows(colors, pad_to=TILE_COLORS)
            tables.append((
                f"{ident}_palette_{c_ident(stem)}",
                f"Variant palette {stem} (from {stem}.gpl). Load at offset "
                "bank n with atma_gfx_palette_set(0x10 * n + row[0], "
                "row[1], row[2], row[3]) and select per cell with "
                "ATMA_TILE_PALETTE_OFFSET(n). Entry 0 is transparency.",
                vrows))
        emit_tiles(out_dir, ident, source_label, per_file, tables,
                   len(palettes[0][1]) - 1,
                   order_note=order_note)
        return

    # Derive mode: first-seen order across the whole batch.
    data = []
    for png in pngs:
        w, h, pixels = read_png(png)
        data.append((png, w, h, pixels))
    if len(data) > 1:
        check_tile_palette_agreement(data)

    palette, index_of = [None], {}
    for png, _w, _h, pixels in data:
        for r, g, b, a in pixels:
            if a < 128:
                continue
            key = to_rgb333(r, g, b)
            if key not in index_of:
                if len(palette) >= TILE_COLORS:
                    die(f"tile mode: {source_label} needs more than "
                        f"{TILE_COLORS - 1} opaque colors; one tilemap "
                        f"palette holds {TILE_COLORS - 1} (+ transparent)\n"
                        "  Fix: reduce colors, split into two banks, or "
                        "author a 16-entry .gpl and pass it with --palette")
                index_of[key] = len(palette)
                palette.append((len(palette), *key))

    rows = fill16(palette)
    mapper = make_mapper_derive(index_of)
    per_file = []
    for png, w, h, pixels in data:
        per_file.extend(tile_slices(png, w, h, pixels, mapper, frames))

    tables = [(
        f"{ident}_palette",
        "Palette rows {index, r, g, b}: Next RGB333 values expanded to "
        "8-bit components. Entry 0 is the transparent color (tile nibble "
        "0), chosen as a marker no real color matches. The table is the "
        "full 16 entries one tilemap palette bank holds; entries past the "
        "art's colors are black.",
        rows)]
    emit_tiles(out_dir, ident, source_label, per_file, tables,
               len(palette) - 1, order_note=order_note)

    if export_path is not None:
        if dir_name is None:
            path = export_path or out_base + ".gpl"
        else:
            path = export_path or os.path.join(out_dir, f"{ident}.gpl")
        write_gpl(path, os.path.splitext(os.path.basename(path))[0],
                  [r[1:] for r in rows])
        print(f"{source_label}: palette ({len(rows)} entries) -> {path}")
    if len(data) > 1:
        print(f"note: shared palette: {len(palette) - 1} opaque color(s) "
              f"across {len(data)} file(s)")


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------

def main():
    ap = argparse.ArgumentParser(
        prog="mkpats.py",
        description="Convert PNG art into C arrays (sprite patterns, "
                    "tilemap tiles, palettes). See the module docstring "
                    "for the full rules.")
    ap.add_argument("input", help="PNG file or directory of PNGs")
    ap.add_argument("output_base",
                    help="output base name (single PNG) or output "
                         "directory (directory input)")
    mode = ap.add_mutually_exclusive_group()
    mode.add_argument("--tiles", action="store_true",
                      help="force tile mode (8x8 4bpp tilemap atoms)")
    mode.add_argument("--patterns", action="store_true",
                      help="force pattern mode (16x16 sprite cells)")
    ap.add_argument("--palette", action="append", default=[],
                    metavar="FILE.gpl",
                    help="ingest an authored .gpl table and pin indices to "
                         "it (tile mode: repeat to emit each as a variant "
                         "palette; the first validates the art)")
    ap.add_argument("--spritesheet", default=None, metavar="FILE.json",
                    help="ingest an Aseprite/LibreSprite JSON spritesheet "
                         "descriptor naming the input PNG and slice each "
                         "frame into tiles (tile mode; implies --tiles)")
    ap.add_argument("--export-palette", nargs="?", const="", default=None,
                    metavar="FILE.gpl",
                    help="write the derived palette as a .gpl for editor "
                         "use (derive mode only; omit the path to name it "
                         "after the output base: <output-base>.gpl for a "
                         "single PNG, <output-dir>/<bank>.gpl for a "
                         "directory input)")
    args = ap.parse_args()

    png = args.input
    if os.path.isdir(png):
        if args.spritesheet:
            die("--spritesheet works on a single PNG input")
        names = sorted(n for n in os.listdir(png)
                       if n.lower().endswith(".png"))
        if not names:
            die(f"{png}: no PNG files")
        pngs = [os.path.join(png, n) for n in names]
        if args.tiles:
            run_tiles(pngs, args.output_base, args.palette,
                      args.export_palette, dir_name=png)
        else:
            run_pattern(pngs, args.output_base, args.palette,
                        args.export_palette, single=False)
        return

    if not png.lower().endswith(".png"):
        die(f"{png}: not a PNG file")
    if args.spritesheet and args.patterns:
        die("--spritesheet slices frames into tiles; it does not combine "
            "with --patterns")
    w, h, _pixels = read_png(png)  # early, for the auto-detect
    if args.tiles or args.spritesheet \
            or (h == TILE and w == TILE and not args.patterns):
        run_tiles([png], args.output_base, args.palette,
                  args.export_palette, spritesheet=args.spritesheet)
    else:
        run_pattern([png], args.output_base, args.palette,
                    args.export_palette, single=True)


if __name__ == "__main__":
    main()
