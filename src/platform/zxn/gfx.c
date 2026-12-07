/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

/**
 * \file gfx.c
 * \brief ZX Next graphics backend: Layer 2 background and hardware sprites.
 * \ingroup gfx
 */

#include <arch/zxn.h>
#include <string.h>
#include "atma/engine.h"
#include "atma/gfx.h"
#include "atma/platform.h"
#include "../../core/tilemap_backend.h"

/**
 * \brief ZX Next graphics backend.
 *
 * Layer 2 (256x192, 8bpp) is the background: atma_gfx_clear and
 * atma_gfx_hline write palette indices straight into the three 16K banks the
 * mode occupies (8, 9, 10). The CPU has no permanent window onto Layer 2
 * memory, so writes page one 8K page at a time into MMU slot 1
 * (0x2000-0x3FFF). Nothing this program links lives there: the crt places
 * code from 0x8000 up (verified against the link map), the crt starts with
 * interrupts disabled so nothing will ever vector through that area, and the
 * program does not return to the boot environment mid-run, so the slot is
 * never restored. A scanline is 256 bytes and a page is 8192, so no hline
 * ever straddles a page boundary.
 *
 * Slot 1 is shared infrastructure, not Layer 2 property: the tilemap's
 * block RAM (tile definitions on MMU page 11, the map on page 14) and
 * the ULA screen (page 10, zeroed once at init as the composite's
 * defined bottom layer) hang off the same window, all mapped through
 * the same slot1_map() funnel, so the one-page cache always reflects
 * whoever paged the window last. All slot 1 paging in the engine goes
 * through slot1_map(); nothing else writes REG_MMU1.
 *
 * Hardware sprites back atma_gfx_sprite_set: 64 slots, 16x16, 8bpp, with 16K
 * of pattern memory = 64 patterns of 256 bytes, exactly what
 * ATMA_MAX_PATTERNS_8BIT advertises. Patterns hold palette indices and the
 * hardware resolves them against the live sprite palette every frame, so
 * atma_gfx_palette_set recolors already-drawn sprites immediately, matching
 * the host backend's hot-swap behaviour.
 */

/** Layer 2 control (NextReg 0x69) is not in z88dk's arch/zxn.h. */
#define ZXN_REG_LAYER2_CONTROL 0x69
#define L2_ENABLE 0x80 /**< Layer 2 enable bit in NextReg 0x69. */

/**
 * \brief First Layer 2 bank.
 *
 * 256x192 8bpp Layer 2 lives in 16K banks 8, 9 and 10 (48K total). This is
 * the power-on state (NextReg 0x12 resets to 8, shadow NextReg 0x13 to 11),
 * but it is NOT inherited at run time: the .nex loader re-pages Layer 2
 * before the program runs (official nexload.asm and ZEsarUX's loader both
 * write NextReg 0x12 = 9, shadow = 12). atma_gfx_init therefore writes the
 * register itself, so the display always reads the banks the engine writes.
 * With banks 8/9/10 selected and the loader's 9/10/11 in force, the picture
 * shows the frame scrolled one full bank (64 rows) up and the bottom third
 * reads unwritten RAM; verified byte-level in ZEsarUX 2026-11-20.
 */
#define L2_BANK_FIRST 8
#define L2_PAGE_BYTES 8192 /**< Bytes per MMU page. */

/** MMU slot 1: 0x2000-0x3FFF, one 8K Layer 2 page at a time. */
#define L2_WINDOW ((u8 *)0x2000)

#define TILEMAP_DEFS_PAGE 11 /* Bank 5 upper 8 KiB: NR 0x6F = 0x20. */
#define TILEMAP_MAP_PAGE 14  /* Bank 7, lower 8 KiB: NR 0x6E = 0x80. */
#define ULA_BACKDROP_PAGE 10 /* Bank 5 lower 8 KiB: the classic ULA screen. */

#define ZXN_REG_TILEMAP_CONTROL 0x6B
#define ZXN_REG_TILEMAP_TRANSPARENCY 0x4C
#define ZXN_REG_TILEMAP_DEFAULT_ATTR 0x6C
#define ZXN_REG_TILEMAP_MAP_BASE 0x6E
#define ZXN_REG_TILEMAP_DEFS_BASE 0x6F
#define ZXN_REG_TILEMAP_CLIP 0x1B /* Clip window, tilemap */
#define ZXN_REG_CLIP_CONTROL 0x1C /* Clip window index resets */

/** Tilemap first palette select (NR 0x43 bits 6-4 = 011) is not in
 * z88dk's arch/zxn.h either. */
#define RPC_SELECT_TILEMAP_PALETTE_0 0x30

/* Blend values on reg 0x15's bits 4-2: the layer-priority field read as
 * 6 (110) and 7 (111), cores 3.1.1+. z88dk names only priorities 0-5. */
#define RSLS_BLEND_ADD  0x18 /* 110: U + L per channel, clamp at 7. */
#define RSLS_BLEND_BIAS 0x1C /* 111: U + L - 5, clamp at 7; level 5 neutral. */

/* 0x68 (REG_ULA_CONTROL) bits 6-5, the blend source selector. z88dk names
 * the four values (RUC_ULA_AS_BLEND_COLOR .. RUC_TILEMAP_AS_BLEND_COLOR)
 * but not the mask. */
#define RUC_BLEND_SRC_MASK 0x60

#define ATMA_TILEMAP_ENABLE       0x80
#define ATMA_TILEMAP_256_TILES    0x00
#define ATMA_TILEMAP_OVER_ULA     0x01
#define ATMA_TILEMAP_40X32        0x00

#define ZXN_REG_TILEMAP_OFFSET_X_MSB 0x2F
#define ZXN_REG_TILEMAP_OFFSET_X_LSB 0x30
#define ZXN_REG_TILEMAP_OFFSET_Y     0x31

static u8 slot1_mapped_page = 0xFF; /* none yet */

static u8 caps_computed = 0;
static u32 cached_caps = 0;

/* WARNING: the following order must match the definitions of
 * ATMA_LAYER_PRIORITY_xxx in gfx.h
 */
static u8 priority_lookup[] = {
    RSLS_LAYER_PRIORITY_SLU,
    RSLS_LAYER_PRIORITY_LSU,
    RSLS_LAYER_PRIORITY_SUL,
    RSLS_LAYER_PRIORITY_LUS,
    RSLS_LAYER_PRIORITY_USL,
    RSLS_LAYER_PRIORITY_ULS
};

#define PRIORITY_LOOKUP_LEN (sizeof(priority_lookup) / sizeof((priority_lookup[0])))

/* The engine's ATMA_LAYER_PRIORITY_* index; sprite_layers_write()
 * translates it into the RSLS register field through the lookup, so
 * atma_gfx_layer_order can return the same domain it is passed. */
static u8 priority = ATMA_LAYER_PRIORITY_SLU;
/** blend_field is the whole bits-4-2 field: 0 = plain SLU priority,
 *  RSLS_BLEND_* for the blend modes (6/7, cores 3.1.1+).
 */
static u8 blend_field = 0;

/**
 * \brief Map absolute MMU page \p mmu_page into slot 1 (0x2000-0x3FFF),
 * skipping the register write when that page already sits there.
 *
 * The cache assumes atma owns slot 1 for the whole run: any code that
 * pages slot 1 must go through here. This is the only MMU slot 1 write
 * in the engine.
 *
 * \param mmu_page Absolute 8K RAM page the register wants. Layer 2
 *        lives at pages 16..21; tilemap block RAM (bank 5, bank 7 low
 *        half) at 10, 11 and 14.
 */
static void slot1_map(u8 mmu_page)
{
    if (mmu_page == slot1_mapped_page) return;
    slot1_mapped_page = mmu_page;
    ZXN_WRITE_REG(REG_MMU1, mmu_page);
}

/**
 * \brief Map Layer 2 page \p page (0..5: which 8K of the 48K Layer 2
 * area) into the window. Dialect converter: Layer 2 pages are relative
 * to L2_BANK_FIRST, the register wants absolute pages, so Layer 2 page
 * N is MMU page (L2_BANK_FIRST * 2) + N.
 * \param page Layer 2 page number: bank * 2 + half.
 */
static void l2_map_page(u8 page)
{
    slot1_map((u8)((L2_BANK_FIRST << 1) + page));
}

/**
 * \brief Map the 8K page holding \p offset into the Layer 2 window.
 * \param offset Byte offset into the 48K Layer 2 area.
 */
static void l2_map(u16 offset)
{
    l2_map_page((u8)(((offset >> 14) * 2) | ((offset >> 13) & 1)));
}

/**
 * \brief Write one 9-bit RGB333 palette entry.
 *
 * Written as the two-byte value form so the low blue bit survives: first
 * byte RRRGGGBB, second byte bit 0 = blue LSB.
 *
 * \param control Palette control value selecting the target palette.
 * \param index Entry to write.
 * \param r Red channel, 8-bit.
 * \param g Green channel, 8-bit.
 * \param b Blue channel, 8-bit.
 */
static void palette_entry(u8 control, u8 index, u8 r, u8 g, u8 b)
{
    ZXN_WRITE_REG(REG_PALETTE_CONTROL, control);
    ZXN_WRITE_REG(REG_PALETTE_INDEX, index);
    ZXN_WRITE_REG(REG_PALETTE_VALUE_16,
                  (u8)(((r >> 5) << 5) | (((g >> 5) & 7) << 2) | ((b >> 6) & 3)));
    ZXN_WRITE_REG(REG_PALETTE_VALUE_16, (u8)((b >> 5) & 1));
}

/**
 * \brief Core version, read once through the nextreg port.
 *
 * NR 0x01: high nibble major, low nibble minor (e.g. 0x32 = core 3.2).
 * NR 0x0E (REG_SUB_VERSION): the sub version, so 3.02.04 decodes as
 * major 3, minor 2, sub 4.
 */
static void core_version(u8 *major, u8 *minor, u8 *sub)
{
    u8 mm = ZXN_READ_REG(REG_VERSION);
    *major = (u8)(mm >> 4);
    *minor = (u8)(mm & 0x0F);
    *sub = ZXN_READ_REG(REG_SUB_VERSION);
}

u32 atma_gfx_caps(void)
{
    if (!caps_computed) {
        u8 major, minor, sub;

        core_version(&major, &minor, &sub);

        /* Numeric tuple compare, never strings: 3.02.00 > 3.1.1 but
         * "3.02.00" < "3.1.1" lexicographically. Test vectors from the
         * roadmap ladder: (3,0,5) no; (3,1,1) yes; (3,2,0) yes. */
        if (major > 3 || (major == 3 &&
            (minor > 1 || (minor == 1 && sub >= 1))))
            {
                cached_caps = ATMA_GFX_CAP_BLEND_ADD | ATMA_GFX_CAP_BLEND_BIAS;
            }

        caps_computed = 1;
        atma_logf("zxn: core %u.%02u.%02u, blend caps %s",
          major, minor, sub,
          cached_caps ? "on" : "off");
    }
    return cached_caps;
}

/**
 * \brief The one owner of NextReg 0x15: sprites enable + layer order +
 *        blend bits, written together so blend composes with sprites and
 *        never clobbers them.
 */
static void sprite_layers_write(void)
{
    ZXN_WRITE_REG(REG_SPRITE_LAYER_SYSTEM,
                  RSLS_SPRITES_VISIBLE | RSLS_SPRITES_OVER_BORDER |
                  priority_lookup[priority] | blend_field);
}

u8 atma_gfx_layer_order(u8 layer_priority)
{
    u8 old_priority = priority;

    if (layer_priority < PRIORITY_LOOKUP_LEN)
        priority = layer_priority;

    if (old_priority != priority)
        sprite_layers_write();

    return priority;
}

void atma_gfx_layer_blend(u8 mode)
{
    u8 field;

    switch (mode) {
    case ATMA_BLEND_OFF:  field = 0;               break;
    case ATMA_BLEND_ADD:  field = RSLS_BLEND_ADD;  break;
    case ATMA_BLEND_BIAS: field = RSLS_BLEND_BIAS; break;
    default:
        atma_log("zxn: unknown blend mode");
        return;
    }

    /* Degrade like cpu_speed: cores older than 3.1.1 lack the blend
     * values. The game's caps() branch at init routes around this; the
     * refusal here keeps an out-of-contract call from half-applying. */
    if (mode != ATMA_BLEND_OFF &&
        !(atma_gfx_caps() & (mode == ATMA_BLEND_ADD
                                ? ATMA_GFX_CAP_BLEND_ADD
                                : ATMA_GFX_CAP_BLEND_BIAS))) {
        atma_log("zxn: core lacks that blend mode, ignoring");
        return;
    }
    blend_field = field;

    sprite_layers_write();

    if (field) {
        /* Blend source: the tilemap, always (0x68 bits 6-5 = 11; 00 ULA,
         * 01 blending off, 10 ULA+tilemap mix). Read-modify-write: the
         * register's other bits (ULA+, stencil, half-pixel scroll) belong
         * to features the engine never touches. */
        ZXN_WRITE_REG(REG_ULA_CONTROL,
                      (u8)((ZXN_READ_REG(REG_ULA_CONTROL)
                            & ~RUC_BLEND_SRC_MASK)
                           | RUC_TILEMAP_AS_BLEND_COLOR));

        /* Wherever U and L are both transparent the fallback colour
         * shows: black, written here too so the mode is self-contained. */
        ZXN_WRITE_REG(REG_FALLBACK_COLOR, 0);
    }
}

void atma_gfx_init(void)
{
    u16 i;

    /* Own the Layer 2 banking. The .nex loader leaves NextReg 0x12 = 9
     * (Layer 2 on banks 9/10/11, per the official nexload reset sequence),
     * but this engine pages Layer 2 as banks 8/9/10. Write the register
     * so the display reads the banks l2_map()/atma_gfx_clear() write. */
    ZXN_WRITE_REG(REG_LAYER_2_RAM_PAGE, L2_BANK_FIRST);

    /* 256x192 8bpp Layer 2, enabled, drawn over the ULA. */
    ZXN_WRITE_REG(ZXN_REG_LAYER2_CONTROL, L2_ENABLE);

    /* Sprite layer on, blend off (plain SLU priority): the one 0x15
     * owner, so a later layer_blend composes instead of clobbering. */
    sprite_layers_write();

    /* Sprite transparency: boot value until the game's palette arrives. */
    ZXN_WRITE_REG(REG_SPRITE_TRANSPARENCY_INDEX, 0);

    /* Global transparency colour 0 (NR 0x14): cleared Layer 2 pixels,
     * which are index 0, become see-through so the tilemap below shows.
     * The host composite keys on the same resolved colour, so every entry
     * that quantizes to black behaves identically on both backends.
     * Palette entry 0 is forced black below to match, and palette_set
     * refuses to recolor it. */
    ZXN_WRITE_REG(REG_GLOBAL_TRANSPARENCY_COLOR, 0);

    /* Tilemap: defs at bank 5 offset 0x2000 (page 11), map at bank 7 first
     * half (page 14). */
    ZXN_WRITE_REG(ZXN_REG_TILEMAP_DEFS_BASE, 0x20);
    ZXN_WRITE_REG(ZXN_REG_TILEMAP_MAP_BASE, 0x80);

    /* Dot 0 of every tile is transparent, checked before the entry's
     * palette offset joins the lookup; 0 is also what init zero-fills. */
    ZXN_WRITE_REG(ZXN_REG_TILEMAP_TRANSPARENCY, 0);

    /* Wherever every layer is transparent the fallback colour shows:
     * black, so the pre-palette tilemap sits on a black backdrop. */
    ZXN_WRITE_REG(REG_FALLBACK_COLOR, 0);

    /* 40x32, 256 tiles, attributes in the map, tilemap over ULA, enabled.
     * Init owns every bit of this register; enable() preserves them. */
    ZXN_WRITE_REG(ZXN_REG_TILEMAP_CONTROL,
                  ATMA_TILEMAP_ENABLE | ATMA_TILEMAP_OVER_ULA);

    /* Clip the tilemap to the 256x192 core. Coordinates are tilemap-
     * surface pixels: the core starts 32px in, and X register units
     * cover 2px each (internal doubling for 80-col support). Reset
     * (0,159,0,255) shows the whole surface including border; this
     * window keeps scrolled ring content out of the border. */
    ZXN_WRITE_REG(ZXN_REG_CLIP_CONTROL, 0x08); /* reset tilemap clip index */
    ZXN_WRITE_REG(ZXN_REG_TILEMAP_CLIP, 16);   /* X1:  32px border, doubled */
    ZXN_WRITE_REG(ZXN_REG_TILEMAP_CLIP, 143);  /* X2:  last core column 287 */
    ZXN_WRITE_REG(ZXN_REG_TILEMAP_CLIP, 32);   /* Y1:  32px border */
    ZXN_WRITE_REG(ZXN_REG_TILEMAP_CLIP, 223);  /* Y2:  last core row */

    /* The engine-owned tile definitions and map start zeroed: un-uploaded
     * tiles render blank, and the zeroed map shows tile 0 everywhere,
     * which is all-transparent. Both live in slot 1's reach. */
    slot1_map(TILEMAP_DEFS_PAGE);
    memset(L2_WINDOW, 0, L2_PAGE_BYTES);
    slot1_map(TILEMAP_MAP_PAGE);
    memset(L2_WINDOW, 0, L2_PAGE_BYTES);

    /* Own the ULA backdrop. Wherever every engine layer is transparent
     * (Layer 2 key, tilemap dot 0) the composite falls through to the
     * ULA, and the .nex loader leaves its RAM holding the browser's last
     * screen. Bank 5 lower is the classic ULA screen; zero it through
     * the slot 1 funnel so the page cache stays honest. A game wanting
     * its own ULA content writes it from its init callback, which runs
     * after this. */
    slot1_map(ULA_BACKDROP_PAGE);
    memset(L2_WINDOW, 0, L2_PAGE_BYTES);

    /* Power-on palette: RGB332, the same table the host backend starts from,
     * so a game that sets no palette still looks identical on both. Entry 0
     * goes through the internal writer, not the public API: init owns it,
     * black, matching the NR 0x14 key written above. */
    palette_entry(RPC_SELECT_LAYER_2_PALETTE_0, 0, 0, 0, 0);
    palette_entry(RPC_SELECT_SPRITES_PALETTE_0, 0, 0, 0, 0);
    palette_entry(RPC_SELECT_TILEMAP_PALETTE_0, 0, 0, 0, 0);
    for (i = 1; i < 256; ++i) {
        atma_gfx_palette_set((u8)i,
                             (u8)(((i >> 5) & 7) * 255 / 7),
                             (u8)(((i >> 2) & 7) * 255 / 7),
                             (u8)((i & 3) * 255 / 3));
    }

    atma_gfx_clear(0);
}

void atma_gfx_shutdown(void) {}

u8 atma_gfx_begin_frame(void) { return 1; }
void atma_gfx_end_frame(void) {}

void atma_gfx_clear(u8 color)
{
    u8 bank;

    /* Three 16K banks, two 8K pages each: six window-sized fills. Routed
     * through l2_map_page so the mapping cache stays honest. */
    for (bank = 0; bank < 3; ++bank) {
        l2_map_page((u8)(bank << 1));
        memset(L2_WINDOW, color, L2_PAGE_BYTES);
        l2_map_page((u8)((bank << 1) | 1));
        memset(L2_WINDOW, color, L2_PAGE_BYTES);
    }
}

void atma_gfx_pixel(i16 x, i16 y, u8 color)
{
    u16 offset;

    /* Clip before converting to unsigned: negative coordinates must not
     * wrap around into Layer 2 memory. */
    if (x < 0 || x >= ATMA_SCREEN_W ||
        y < 0 || y >= ATMA_SCREEN_H) {
        return;
    }

    /* Layer 2 is 256 pixels wide, so each row starts 256 bytes after
     * the previous one. */
    offset = (u16)((u16)y * ATMA_SCREEN_W + (u16)x);

    /* Map the 8K Layer 2 page containing this pixel into the CPU window,
     * then write at its offset within that page. */
    l2_map(offset);
    L2_WINDOW[offset & (L2_PAGE_BYTES - 1)] = color;
}

/* SDCC passes params on the stack: src at ix+4, dst at ix+6, n at ix+8.
 * Caller cleans the stack. The #asm block must live inside the function
 * body (SDCC rejects file-scope asm), and SDCC's enter_ix prologue has
 * already pushed ix and set ix = sp when the block runs, so the block
 * uses that frame directly and falls through to SDCC's pop ix / ret. */
static void l2_row_copy(const u8 *src, u8 *dst, u16 n)
{
    src; dst; n;
#asm
    ld l,(ix+4)
    ld h,(ix+5)    ; hl = src
    ld e,(ix+6)
    ld d,(ix+7)    ; de = dst
    ld c,(ix+8)
    ld b,(ix+9)    ; bc = n
    ld a,b
    or c
    jr z,l2rc_done ; LDIRX with bc=0 would copy 64K
    xor a          ; skip-on-0: LDIRX does not write bytes equal to A
    ldirx
.l2rc_done
#endasm
}

void atma_gfx_blit(i16 x, i16 y, u8 w, u8 h, const u8 *pixels)
{
    u16 row;
    const u8 *src;

    if (!pixels || !w || !h) return;

    src = pixels;
    for (row = 0; row < h; ++row, src += w) {
        i32 dst_y = (i32)y + (i32)row;
        i32 src_x = 0;
        i32 dst_x = (i32)x;
        i32 count;
        u16 dst_offset;
        u8 *dst;

        if (dst_y < 0 || dst_y >= ATMA_SCREEN_H) continue;

        /* Clip the left edge, advancing the source start as needed. */
        if (dst_x < 0) {
            src_x = -dst_x;
            dst_x = 0;
        }

        if (dst_x >= ATMA_SCREEN_W || src_x >= w) continue;

        count = (i32)w - src_x;
        if (count > ATMA_SCREEN_W - dst_x)
            count = ATMA_SCREEN_W - dst_x;
        if (count <= 0) continue;

        dst_offset = (u16)((u32)dst_y * ATMA_SCREEN_W + (u32)dst_x);
        l2_map(dst_offset);
        dst = L2_WINDOW + (dst_offset & (L2_PAGE_BYTES - 1));

        /* The whole per-pixel loop, skip-on-0 included, is one LDIRX.
         * src must not live in MMU slot 1 (0x2000-0x3FFF): the helper's
         * DE writes through the same window its HL reads. Nothing links
         * there (see the file comment), so that holds by construction.
         * LDIRX is interruptible mid-copy; safe today because the engine
         * ISR never writes slot 1. */
        l2_row_copy(src + (u16)src_x, dst, (u16)count);
    }
}

void atma_gfx_mask(i16 x, i16 y, u8 w, u8 h, const u8 *mask, u8 ink)
{
    u16 row;
    u16 stride;
    const u8 *mrow;

    if (!mask || !w || !h) return;

    stride = (u16)((w + 7) >> 3);
    mrow = mask;
    for (row = 0; row < h; ++row, mrow += stride) {
        i32 dst_y = (i32)y + (i32)row;
        i32 src_bit = 0;
        i32 dst_x = (i32)x;
        i32 count;
        u16 dst_offset;
        u16 col;
        u8 *dst;

        if (dst_y < 0 || dst_y >= ATMA_SCREEN_H) continue;
        if (dst_x < 0) { src_bit = -dst_x; dst_x = 0; }
        if (dst_x >= ATMA_SCREEN_W || src_bit >= (i32)w) continue;

        count = (i32)w - src_bit;
        if (count > ATMA_SCREEN_W - dst_x)
            count = ATMA_SCREEN_W - dst_x;
        if (count <= 0) continue;

        dst_offset = (u16)((u32)dst_y * ATMA_SCREEN_W + (u32)dst_x);
        l2_map(dst_offset);
        dst = L2_WINDOW + (dst_offset & (L2_PAGE_BYTES - 1));

        for (col = 0; col < (u16)count; ++col) {
            u16 bit = (u16)src_bit + col;
            if (mrow[bit >> 3] & (0x80 >> (bit & 7))) dst[col] = ink;
        }
    }
}

void atma_gfx_hline(u8 y, u8 color)
{
    u16 offset = (u16)((u16)y << 8);

    l2_map(offset);
    memset(L2_WINDOW + (offset & (L2_PAGE_BYTES - 1)), color, ATMA_SCREEN_W);
}

void atma_gfx_palette_set(u8 index, u8 r, u8 g, u8 b)
{
    /* Entry 0 is the transparency key and the engine owns it: sprites and
     * the tilemap key on index 0 (regs 0x4B/0x4C), and Layer 2 keys on the
     * colour (NR 0x14, black since init loaded it from entry 0; the host
     * composite compares against the same colour). Recoloring entry 0
     * would leave sprites and the tilemap transparent but turn every
     * cleared Layer 2 pixel opaque, breaking the clear-means-transparent
     * contract. Init forces it black through palette_entry directly. */
    if (index == 0) {
        atma_log("zxn: palette entry 0 is reserved (transparency key)");
        return;
    }

    /* Layer 2, sprites and the tilemap have separate 256-entry palettes on
     * the Next; the engine exposes one table, so all three get the entry.
     * The tilemap's matters even while its layer is off: the entry's
     * palette-offset nibble indexes this palette, and colors must be live
     * the moment tilemap_enable turns the layer back on. */
    palette_entry(RPC_SELECT_LAYER_2_PALETTE_0, index, r, g, b);
    palette_entry(RPC_SELECT_SPRITES_PALETTE_0, index, r, g, b);
    palette_entry(RPC_SELECT_TILEMAP_PALETTE_0, index, r, g, b);
}

void atma_gfx_sprite_set(u8 slot, i16 x, i16 y, u8 pattern, u8 flags)
{
    /* The sprite coordinate system is border-based 320x256 even when
     * sprites never draw on the border: screen (0, 0) is attribute
     * (32, 32), so add the border margin before splitting into attribute
     * bytes. Partially off-screen placements keep working: screen -16
     * becomes border 16, just left of the visible area. */
    u16 ux = (u16)(x + 32);
    u16 uy = (u16)(y + 32);

    if (slot >= ATMA_MAX_SPRITES) return;

    /* Select the slot, then stream the five attribute bytes: X LSB, Y LSB,
     * flags + X MSB, visible + pattern, Y MSB. The engine's ATMA_SPR_MIRROR_X
     * / _Y / _ROTATE bits already sit on the register's bits 3 / 2 / 1. */
    IO_SPRITE_SLOT = slot;
    IO_SPRITE_ATTRIBUTE = (u8)(ux & 0xFF);
    IO_SPRITE_ATTRIBUTE = (u8)(uy & 0xFF);
    IO_SPRITE_ATTRIBUTE = (u8)(((ux >> 8) & 1) |
                               (flags & (ATMA_SPR_MIRROR_X |
                                         ATMA_SPR_MIRROR_Y |
                                         ATMA_SPR_ROTATE)));
    IO_SPRITE_ATTRIBUTE = (u8)(0x80 | 0x40 | (pattern & 0x3F));
    IO_SPRITE_ATTRIBUTE = (u8)((uy >> 8) & 1);
}

void atma_gfx_sprite_hide(u8 slot)
{
    u8 i;

    if (slot >= ATMA_MAX_SPRITES) return;

    /* Four bytes, not five: byte 4 written with the E bit clear marks a
     * complete four-byte attribute record, and the hardware's attribute
     * pointer advances to the next slot right here. A fifth write would
     * land in that slot's X LSB and corrupt it. */
    IO_SPRITE_SLOT = slot;
    for (i = 0; i < 4; ++i) IO_SPRITE_ATTRIBUTE = 0;
}

int atma_gfx_pattern_set_indexed(u8 pattern, const u8 *pixels)
{
    u16 i;

    if (!pixels) return -1;
    if (pattern >= ATMA_MAX_PATTERNS_8BIT) {
        atma_log("zxn: pattern id beyond the 64 the hardware stores");
        return -1;
    }

    /* Port 0x303B selects the pattern as well as the sprite slot, and resets
     * the pattern pointer to the start of that pattern. Port 0x5B is then
     * pure data: every write stores a byte and auto-increments, rolling over
     * from pattern 63 back to 0. There is no address latch, so the pattern
     * number must come from 0x303B - writing two address bytes to 0x5B would
     * store them as the first two pixels. */
    IO_SPRITE_SLOT = pattern;
    for (i = 0; i < ATMA_PATTERN_BYTES; ++i) IO_SPRITE_PATTERN = pixels[i];

    return 0;
}

int atma_gfx_tile_set(u8 tile, const u8 *pixels)
{
    u16 offset;

    if (!pixels) {
        atma_log("zxn: tile upload requires pixel data");
        return -1;
    }

    /* The 256 definitions occupy one 8K page in bank 5:
     * tile N starts at byte N * 32. */
    offset = (u16)((u16)tile * ATMA_TILE_BYTES);
    slot1_map(TILEMAP_DEFS_PAGE);
    memcpy(L2_WINDOW + offset, pixels, ATMA_TILE_BYTES);

    return 0;
}

void atma_gfx_tilemap_cell(i16 col, i16 row, u16 entry)
{
    i32 map_x = (i32)col + ATMA_TILEMAP_RING;
    i32 map_y = (i32)row + ATMA_TILEMAP_RING;
    u16 offset;

    if (map_x < 0 || map_x >= ATMA_TILEMAP_W ||
        map_y < 0 || map_y >= ATMA_TILEMAP_H) {
        return;
    }

    offset = (u16)((map_y * ATMA_TILEMAP_W + map_x) * 2);
    slot1_map(TILEMAP_MAP_PAGE);
    L2_WINDOW[offset]     = (u8)(entry & 0xFF);
    L2_WINDOW[offset + 1] = (u8)(entry >> 8);
}

void atma_gfx_tilemap_cells(i16 col, i16 row, u8 w, u8 h,
                            const u16 *entries)
{
    u16 src_row;

    if (!entries || !w || !h) return;

    for (src_row = 0; src_row < h; ++src_row) {
        i32 map_y = (i32)row + src_row + ATMA_TILEMAP_RING;
        i32 map_x = (i32)col + ATMA_TILEMAP_RING;
        i32 src_col = 0;
        i32 count;
        u16 offset;
        u16 cell;
        const u16 *src;
        u8 *dst;

        if (map_y < 0 || map_y >= ATMA_TILEMAP_H) continue;

        /* Clip the left edge, advancing the source start. */
        if (map_x < 0) {
            src_col = -map_x;
            map_x = 0;
        }

        if (map_x >= ATMA_TILEMAP_W || src_col >= w) continue;

        count = (i32)w - src_col;
        if (count > ATMA_TILEMAP_W - map_x)
            count = ATMA_TILEMAP_W - map_x;
        if (count <= 0) continue;

        offset = (u16)((map_y * ATMA_TILEMAP_W + map_x) * 2);
        slot1_map(TILEMAP_MAP_PAGE);
        dst = L2_WINDOW + offset;

        /* Keep the source stride equal to the original width, even when
         * clipping removes cells from the left or right edge. */
        src = entries + (u16)(src_row * w) + (u16)src_col;
        for (cell = 0; cell < (u16)count; ++cell) {
            u16 entry = src[cell];
            dst[cell * 2]     = (u8)(entry & 0xFF);
            dst[cell * 2 + 1] = (u8)(entry >> 8);
        }
    }
}

void atma_gfx_tilemap_enable(u8 on)
{
    /* Init owns every other bit of 0x6B (40x32, attributes in map, first
     * palette, 256 tiles); this only flips the enable, leaving them as
     * init set them. Reading first would also be fine, but nothing else
     * writes this register, so the composed form is one write cheaper. */
    u8 control = ATMA_TILEMAP_256_TILES |
                 ATMA_TILEMAP_OVER_ULA |
                 ATMA_TILEMAP_40X32;

    if (on)
        control |= ATMA_TILEMAP_ENABLE;

    ZXN_WRITE_REG(ZXN_REG_TILEMAP_CONTROL, control);
}

/**
 * \brief Copy \p count u16 entries to consecutive map cells.
 *
 * The map's cells are two bytes, low byte first; the game's entries are
 * u16 in RAM, so this is the expansion point a DMA-based repaint would
 * replace wholesale. \p map_off is row-aligned by the caller and a full
 * row is 80 bytes, so the write never crosses the 8K map page.
 */
static void map_put_entries(u16 map_off, const u16 *src, u8 count)
{
    slot1_map(TILEMAP_MAP_PAGE);
    while (count--) {
        u16 entry = *src++;
        L2_WINDOW[map_off++] = (u8)(entry & 0xFF);
        L2_WINDOW[map_off++] = (u8)(entry >> 8);
    }
}

/**
 * \brief Paint the 40x32 window from the world at camera (\p cam_col,
 *        \p cam_row).
 *
 * Policy C, the full repaint: 2560 bytes per call, the window a pure
 * function of the camera, no incremental bookkeeping to get wrong.
 * Rows outside the world (and columns too, via world_at) read tile 0,
 * transparent, so a map edge shows the backdrop.
 *
 * Cost discipline: attach, jumps and diagonals pay this; the steady
 * scroll state pays the edge stream (stream_cell) instead, 64 or 80
 * bytes per cell step. This repaint is also the reference the stream
 * path is checked against in tests.
 */
void atma_tilemap_backend_repaint(u8 cam_col, u8 cam_row)
{
    u8 row;
    u8 col;
    u16 entries[ATMA_TILEMAP_W];
    const u16 *cells = atma_tilemap_world_cells();

    if (!cells) return;

    for (row = 0; row < ATMA_TILEMAP_H; ++row) {
        i32 wy = (i32)cam_row + (i32)row - ATMA_TILEMAP_RING;

        for (col = 0; col < ATMA_TILEMAP_W; ++col) {
            entries[col] = atma_tilemap_world_at(
                (i32)cam_col + (i32)col - ATMA_TILEMAP_RING, wy);
        }

        map_put_entries((u16)((u16)row * ATMA_TILEMAP_W * 2),
                        entries, ATMA_TILEMAP_W);
    }
}

/**
 * \brief Write one entry into the hardware window map.
 *
 * The streaming write: one cell, in map coordinates, straight through
 * the slot-1 window. The page stays mapped after the first cell (the
 * slot cache absorbs the repeat), so a 32-cell column costs one
 * map-page switch and 64 byte writes.
 */
void atma_tilemap_backend_stream_cell(u8 map_col, u8 map_row, u16 entry)
{
    u16 offset = (u16)(((u16)map_row * ATMA_TILEMAP_W + (u16)map_col) * 2);

    slot1_map(TILEMAP_MAP_PAGE);
    L2_WINDOW[offset]     = (u8)(entry & 0xFF);
    L2_WINDOW[offset + 1] = (u8)(entry >> 8);
}

/**
 * \brief Set the window's pixel scroll offset within the map surface.
 *
 * Same register split as the classic path; core hands a clean surface
 * offset (0..319 X / 0..255 Y) and the 10-bit X split eats the one
 * bit that matters in 40-col mode.
 */
void atma_tilemap_backend_scroll_hw(u16 px_x, u16 px_y)
{
    u16 hw_x = px_x % (ATMA_TILEMAP_W * 8);
    u16 hw_y = px_y % (ATMA_TILEMAP_H * 8);

    /* Core pre-wraps into the surface domain; this mod is idempotent
     * and keeps the invariant local to the register writer. */
    hw_x %= (ATMA_TILEMAP_W * 8);
    hw_y %= (ATMA_TILEMAP_H * 8);

    ZXN_WRITE_REG(ZXN_REG_TILEMAP_OFFSET_X_MSB, (u8)((hw_x >> 8) & 0x01));
    ZXN_WRITE_REG(ZXN_REG_TILEMAP_OFFSET_X_LSB, (u8)(hw_x & 0xFF));
    ZXN_WRITE_REG(ZXN_REG_TILEMAP_OFFSET_Y,     (u8)(hw_y & 0xFF));
}

static u16 tilemap_wrap_scroll(i16 value, u16 extent)
{
    i32 wrapped = (i32)value % extent;
    if (wrapped < 0) wrapped += extent;
    return (u16)wrapped;
}

void atma_gfx_tilemap_scroll(i16 x, i16 y)
{
    /* With a world attached, the scroll offset belongs to the camera:
     * apply the request to it, matching the host backend. The wrap
     * makes free scrolling around the attach point compose the same on
     * both backends; repaint clamps at the map edge. */
    if (atma_tilemap_world_cells()) {
        i32 cx = (i32)atma_tilemap_world_cam_col();
        i32 cy = (i32)atma_tilemap_world_cam_row();

        atma_gfx_tilemap_world_scroll(
            (u8)(cx + tilemap_wrap_scroll(x, ATMA_TILEMAP_W * 8)),
            (u8)(cy + tilemap_wrap_scroll(y, ATMA_TILEMAP_H * 8)));
        return;
    }

    /* No world: the classic 40x32 surface. atma scroll 0 = the classic
     * framing, so the window starts RING*8 pixels into the map. Sign
     * convention: +x pans the window rightward through the map. If the
     * ruler demo shows the world moving the wrong way, negate map_x /
     * map_y here and nowhere else. */
    {
        u16 map_x = tilemap_wrap_scroll(x, ATMA_TILEMAP_W * 8);
        u16 map_y = tilemap_wrap_scroll(y, ATMA_TILEMAP_H * 8);

        atma_tilemap_backend_scroll_hw(
            (u16)((ATMA_TILEMAP_RING * 8 + map_x) % (ATMA_TILEMAP_W * 8)),
            (u16)((ATMA_TILEMAP_RING * 8 + map_y) % (ATMA_TILEMAP_H * 8)));
    }
}
