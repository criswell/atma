/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

/**
 * \file host_gfx.c
 * \brief Host graphics on the SDL3 renderer.
 * \ingroup gfx
 */

#include <SDL3/SDL.h>
#include <string.h>
#include "atma/gfx.h"
#include "atma/host.h"
#include "atma/platform.h"
#include "host_internal.h"
#include "../../core/tilemap_backend.h"

/**
 * \brief Host graphics on the SDL3 renderer.
 *
 * The renderer's logical presentation pins the drawing space to the Next's
 * 256x192 and letterboxes it into the window, so resizing and fullscreen
 * rescale automatically (nearest neighbour, so pixels stay crisp). Sprites
 * draw in slot order, higher slots on top, like the Next.
 *
 * The frame is rasterized into a real 256x192 target texture and only that
 * is scaled to the window, in whole-number steps. Sprites therefore snap to
 * the logical pixel grid just like Next hardware, instead of gliding over
 * sub-pixel window positions.
 *
 * Layer 2 is a byte-per-pixel memory model, not a draw list: clear and
 * hline write palette indices into l2_vram, and end_frame resolves the
 * bytes against the live palette into a texture composited under the
 * sprites. That matches the Next, where Layer 2 is persistent memory the
 * display reads every scanline: content drawn once in on_init survives
 * every frame, and mid-run palette edits recolor it. Drawing into
 * l2_vram works from anywhere, including before the first begin_frame.
 *
 * Palette discipline: the host is not more capable than the Next. Colors
 * are quantized to the Next's 9-bit RGB333 (see palette_quantize below), so
 * the window shows byte-for-byte what the hardware will. Pattern uploads
 * are indexed bytes resolved through the same table, exactly what the zxn
 * backend pokes into sprite pattern memory, and they are RE-RESOLVED when
 * the palette changes (palette_flush), so hot-swapping the palette
 * underneath a sprite recolors it here exactly as the Next's hardware
 * resolves indices at render time.
 */

/** Initial window scale factor, in logical pixels per window pixel. */
#define SCALE_START 3

/** Per-slot sprite state, as set by atma_gfx_sprite_set(). */
typedef struct {
    i16 x, y;        /**< Screen position in logical pixels. */
    u8 pattern, flags; /**< Pattern id and ATMA_SPR_* attribute bits. */
    u8 visible;      /**< Cleared by atma_gfx_sprite_hide(). */
} sprite_state;

static SDL_Window *window;
static SDL_Renderer *renderer;
static SDL_Texture *screen;
/** Byte-per-pixel Layer 2 model: indices, resolved to l2_tex at scanout. */
static u8 l2_vram[ATMA_SCREEN_W * ATMA_SCREEN_H];
static SDL_Texture *l2_tex;
static SDL_Texture *patterns[ATMA_MAX_PATTERNS];
static u16 pattern_w[ATMA_MAX_PATTERNS];
static u16 pattern_h[ATMA_MAX_PATTERNS];
static sprite_state sprites[ATMA_MAX_SPRITES];
static SDL_Color palette[256];
static u8 l2_dirty;

/**
 * \brief Raw indexed bytes of every uploaded pattern, kept so the palette
 *        can be re-resolved on change.
 *
 * Hot-swap parity with the Next, where pattern memory holds indices and the
 * hardware resolves them against the live palette every frame. 64 x 256
 * bytes = 16K: exactly the Next's sprite pattern memory. pattern_live marks
 * slots with an SDL texture to update.
 */
static u8 pattern_bytes[ATMA_MAX_PATTERNS_8BIT][ATMA_PATTERN_BYTES];
static u8 pattern_live[ATMA_MAX_PATTERNS_8BIT];
static u8 palette_dirty;

/** Packed 8x8, 4bpp tile definitions, matching the ZXN's 256-tile store. */
static u8 tile_defs[ATMA_MAX_TILES][ATMA_TILE_BYTES];
static u16 tilemap_entries[ATMA_TILEMAP_W * ATMA_TILEMAP_H];
static u8 tilemap_enabled;
static SDL_Texture *tilemap_tex;
static u8 tilemap_rgba[ATMA_SCREEN_W * ATMA_SCREEN_H * 4];
/** Active ATMA_BLEND_* mode: OFF composites textures on the GPU stack,
 *  ADD/BIAS run blend_resolve()'s CPU pass instead. */
static u8 layer_blend_mode;
/** Selected front-to-back priority of the Next's sprite, Layer 2 and ULA
 *  planes. The tilemap is rendered as part of the ULA plane. */
static u8 layer_order = ATMA_LAYER_PRIORITY_SLU;

/** Normalized offsets so no truncation */
static u16 tilemap_scroll_x;
static u16 tilemap_scroll_y;

/**
 * \brief The Next's RGB333 color space: 3 bits of red, 3 of green, 3 of
 *        blue (9-bit color, 512 distinct values).
 *
 * Quantize every entry so host and Next show identical colors. The Next's
 * default palette is its RGB332 subset (the engine starts there via
 * palette_default).
 */
static SDL_Color palette_quantize(u8 r, u8 g, u8 b)
{
    SDL_Color c;
    c.r = (Uint8)(((r >> 5) * 255) / 7);
    c.g = (Uint8)(((g >> 5) * 255) / 7);
    c.b = (Uint8)(((b >> 5) * 255) / 7);
    c.a = 255;
    return c;
}

static void palette_default(void)
{
    int i;
    /* RGB332 expansion, which is also the Next's default 8-bit palette:
     * blue's 2 bits replicated by the quantizer's /7 rounding to fill the
     * 9-bit entry. Entry = index, so power-on colors need no setup. */
    for (i = 0; i < 256; ++i) {
        palette[i] = palette_quantize((u8)(((i >> 5) & 7) * 255 / 7),
                                      (u8)(((i >> 2) & 7) * 255 / 7),
                                      (u8)((i & 3) * 255 / 3));
    }
    palette_dirty = 1;
}

/**
 * \brief Re-resolve one pattern's indexed bytes against the live palette
 *        into its texture.
 *
 * Byte 0 stays transparent (alpha 0) regardless of entry 0's RGB: the
 * engine-wide rule, mapped on zxn via the transparency index register.
 */
static void pattern_resolve(u8 pattern)
{
    u8 rgba[ATMA_PATTERN_BYTES * 4];
    int i;

    for (i = 0; i < ATMA_PATTERN_BYTES; ++i) {
        const SDL_Color *c = &palette[pattern_bytes[pattern][i]];
        rgba[i * 4 + 0] = c->r;
        rgba[i * 4 + 1] = c->g;
        rgba[i * 4 + 2] = c->b;
        rgba[i * 4 + 3] = pattern_bytes[pattern][i] == 0 ? 0 : 255;
    }
    SDL_UpdateTexture(patterns[pattern], NULL, rgba, 16 * 4);
}

/**
 * \brief True when a resolved colour is the Layer 2 transparency key.
 *
 * The key is the colour, exactly as on the Next (NR 0x14, loaded from
 * entry 0 at init): every RGB333 level zero. Entry 0 is pinned black and
 * unrecolorable, and palette_quantize maps level 0 to channel 0, so a
 * channel reading zero means its level is zero. Any entry quantizing to
 * black is therefore transparent on Layer 2 here too, not just index 0:
 * hardware parity, including the near-black cases. Sprites and tilemap
 * dots stay index-keyed on both backends (their registers are indexes),
 * so this predicate applies to Layer 2 only.
 */
static u8 color_is_key(const SDL_Color *c)
{
    return (u8)(c->r == 0 && c->g == 0 && c->b == 0);
}

/**
 * \brief Resolve the Layer 2 model's bytes against the live palette into
 *        its texture.
 *
 * Runs when the palette changed or the VRAM was written this frame; one
 * 256x192 pass per scanout at most, like the Next resolving Layer 2 during
 * display fetch. Pixels whose resolved colour is the transparency key
 * (color_is_key: all three RGB333 levels zero, the NR 0x14 value) resolve
 * alpha 0 so the layers below show through; every other pixel is opaque.
 */
static void l2_resolve(void)
{
    u8 rgba[ATMA_SCREEN_W * ATMA_SCREEN_H * 4];
    int i;
    const int n = ATMA_SCREEN_W * ATMA_SCREEN_H;

    for (i = 0; i < n; ++i) {
        const SDL_Color *c = &palette[l2_vram[i]];
        rgba[i * 4 + 0] = c->r;
        rgba[i * 4 + 1] = c->g;
        rgba[i * 4 + 2] = c->b;
        rgba[i * 4 + 3] = color_is_key(c) ? 0 : 255;
    }
    SDL_UpdateTexture(l2_tex, NULL, rgba, ATMA_SCREEN_W * 4);
    l2_dirty = 0;
}

/**
 * \brief Recover the 3-bit level from an 8-bit channel that
 *        palette_quantize expanded.
 */
static u8 level3(u8 c)
{
    return (u8)((c * 7 + 127) / 255);
}

/**
 * \brief Composite the tilemap under Layer 2 with the zxn's blend math
 *        and resolve the result into l2_tex.
 *
 * ADD adds the two layers' 3-bit levels and clamps at 7; BIAS subtracts 5
 * after the add (level 5 neutral, shading both ways). Where either layer
 * is transparent the other shows unchanged (core 3.1.1 behaviour); where
 * both are, the fallback colour shows (black, via the frame clear). One
 * 256x192 CPU pass per frame, the same cost class as l2_resolve. This is
 * the host's whole blend implementation: the zxn look in exact 3-bit
 * math, not SDL's blend modes.
 */
static void blend_resolve(void)
{
    u8 rgba[ATMA_SCREEN_W * ATMA_SCREEN_H * 4];
    const int bias = (layer_blend_mode == ATMA_BLEND_BIAS) ? 5 : 0;
    int i;

    for (i = 0; i < ATMA_SCREEN_W * ATMA_SCREEN_H; ++i) {
        const SDL_Color *l2c = &palette[l2_vram[i]];
        const u8 l2ch[3] = { l2c->r, l2c->g, l2c->b };
        const u8 *tm = &tilemap_rgba[i * 4];
        const u8 l2_opaque = !color_is_key(l2c);
        const u8 tm_alpha = tilemap_enabled ? tm[3] : 0;
        u8 *out = &rgba[i * 4];
        int ch;

        if (l2_opaque && tm_alpha) {
            for (ch = 0; ch < 3; ++ch) {
                int level = level3(l2ch[ch]) + level3(tm[ch]) - bias;
                if (level > 7) level = 7;
                if (level < 0) level = 0;
                out[ch] = (u8)(level * 255 / 7);
            }
            out[3] = 255;
        } else if (l2_opaque) {
            out[0] = l2ch[0];
            out[1] = l2ch[1];
            out[2] = l2ch[2];
            out[3] = 255;
        } else if (tm_alpha) {
            out[0] = tm[0];
            out[1] = tm[1];
            out[2] = tm[2];
            out[3] = 255;
        } else {
            out[0] = 0;
            out[1] = 0;
            out[2] = 0;
            out[3] = 0;
        }
    }

    SDL_UpdateTexture(l2_tex, NULL, rgba, ATMA_SCREEN_W * 4);
    l2_dirty = 0;
}

/**
 * \brief Push palette changes into every live pattern texture.
 *
 * Called once per frame at most; a palette edit between frames costs one
 * batched refresh here, matching the Next's resolve-at-render semantics.
 */
static void palette_flush(void)
{
    u8 p;

    if (!palette_dirty) return;
    for (p = 0; p < ATMA_MAX_PATTERNS_8BIT; ++p) {
        if (pattern_live[p]) pattern_resolve(p);
    }
    palette_dirty = 0;
    l2_dirty = 1;
}

/** Resolve every visible tilemap cell into tilemap_rgba. Should not be
 *  called externally */
static void tilemap_resolve(void)
{
    int screen_y, screen_x;

    for (screen_y = 0; screen_y < ATMA_SCREEN_H; ++screen_y) {
        for (screen_x = 0; screen_x < ATMA_SCREEN_W; ++screen_x) {
            const int map_w = ATMA_TILEMAP_W * 8;
            const int map_h = ATMA_TILEMAP_H * 8;
            int map_px = (ATMA_TILEMAP_RING * 8 +
                          tilemap_scroll_x + screen_x) % map_w;
            int map_py = (ATMA_TILEMAP_RING * 8 +
                          tilemap_scroll_y + screen_y) % map_h;
            int cell_x = map_px / 8;
            int cell_y = map_py / 8;
            int dx = map_px & 7;
            int dy = map_py & 7;
            u16 entry = tilemap_entries[cell_y * ATMA_TILEMAP_W + cell_x];
            u8 tile = (u8)(entry & 0x00FF);
            u8 palette_base = (u8)((entry >> 8) & 0x00F0);
            int src_x, src_y;
            u8 packed, dot;
            int pos = (screen_y * ATMA_SCREEN_W + screen_x) * 4;

            /* Undo the mirrors, which are applied after rotation. */
            if (entry & ATMA_TILE_MIRROR_X) dx = 7 - dx;
            if (entry & ATMA_TILE_MIRROR_Y) dy = 7 - dy;

            /* Invert the clockwise rotation used by the tile transform. */
            if (entry & ATMA_TILE_ROTATE) {
                src_x = dy;
                src_y = 7 - dx;
            } else {
                src_x = dx;
                src_y = dy;
            }

            packed = tile_defs[tile][src_y * 4 + src_x / 2];
            dot = (src_x & 1) ? (packed & 0x0F) : (packed >> 4);

            if (dot == 0) {
                tilemap_rgba[pos + 0] = 0;
                tilemap_rgba[pos + 1] = 0;
                tilemap_rgba[pos + 2] = 0;
                tilemap_rgba[pos + 3] = 0;
            } else {
                const SDL_Color *color = &palette[palette_base | dot];
                tilemap_rgba[pos + 0] = color->r;
                tilemap_rgba[pos + 1] = color->g;
                tilemap_rgba[pos + 2] = color->b;
                tilemap_rgba[pos + 3] = 255;
            }
        }
    }
}

/** Draw the actual tilemap. Should not be called externally */
static void tilemap_draw(void)
{
    if (!tilemap_tex) return;

    tilemap_resolve();
    SDL_UpdateTexture(tilemap_tex, NULL, tilemap_rgba, ATMA_SCREEN_W * 4);
    SDL_RenderTexture(renderer, tilemap_tex, NULL, NULL);
}

/** Draw Layer 2 at its position in the selected priority order. */
static void layer2_draw(void)
{
    if (l2_dirty) l2_resolve();
    SDL_SetTextureBlendMode(l2_tex, SDL_BLENDMODE_BLEND);
    SDL_RenderTexture(renderer, l2_tex, NULL, NULL);
}

/** Draw the sprite plane, preserving the existing slot-order behavior. */
static void sprites_draw(void)
{
    int i;

    for (i = 0; i < ATMA_MAX_SPRITES; ++i) {
        const sprite_state *s = &sprites[i];
        SDL_FRect dst;
        SDL_FlipMode flip = SDL_FLIP_NONE;
        double angle = 0.0;

        if (!s->visible || !patterns[s->pattern]) continue;

        dst.x = s->x;
        dst.y = s->y;
        dst.w = pattern_w[s->pattern];
        dst.h = pattern_h[s->pattern];
        if (s->flags & ATMA_SPR_ROTATE) angle = 90.0;
        if (s->flags & ATMA_SPR_MIRROR_X) flip |= SDL_FLIP_HORIZONTAL;
        if (s->flags & ATMA_SPR_MIRROR_Y) flip |= SDL_FLIP_VERTICAL;
        SDL_RenderTextureRotated(renderer, patterns[s->pattern], NULL, &dst,
                                 angle, NULL, flip);
    }
}

/**
 * Draw normal (non-blended) layers back-to-front. The order constants name
 * the hardware's front-to-back priority, so each case draws the reverse.
 */
static void layers_draw_in_order(void)
{
    switch (layer_order) {
    case ATMA_LAYER_PRIORITY_LSU: /* L > S > U */
        if (tilemap_enabled) tilemap_draw();
        sprites_draw();
        layer2_draw();
        break;
    case ATMA_LAYER_PRIORITY_SUL: /* S > U > L */
        layer2_draw();
        if (tilemap_enabled) tilemap_draw();
        sprites_draw();
        break;
    case ATMA_LAYER_PRIORITY_LUS: /* L > U > S */
        sprites_draw();
        if (tilemap_enabled) tilemap_draw();
        layer2_draw();
        break;
    case ATMA_LAYER_PRIORITY_USL: /* U > S > L */
        layer2_draw();
        sprites_draw();
        if (tilemap_enabled) tilemap_draw();
        break;
    case ATMA_LAYER_PRIORITY_ULS: /* U > L > S */
        sprites_draw();
        layer2_draw();
        if (tilemap_enabled) tilemap_draw();
        break;
    case ATMA_LAYER_PRIORITY_SLU: /* S > L > U; default */
    default:
        if (tilemap_enabled) tilemap_draw();
        layer2_draw();
        sprites_draw();
        break;
    }
}

u8 atma_gfx_layer_order(u8 order)
{
    u8 old = layer_order;

    switch (order) {
    case ATMA_LAYER_PRIORITY_SLU:
    case ATMA_LAYER_PRIORITY_LSU:
    case ATMA_LAYER_PRIORITY_SUL:
    case ATMA_LAYER_PRIORITY_LUS:
    case ATMA_LAYER_PRIORITY_USL:
    case ATMA_LAYER_PRIORITY_ULS:
        layer_order = order;
        break;
    default:
        SDL_Log("atma: unknown layer order %u", order);
        break;
    }

    return layer_order != old ? layer_order : old;
}

u32 atma_gfx_caps(void)
{
    /* Host blend ships as blend_resolve(): the zxn's exact 3-bit
     * add-clamp on quantized palette levels, not SDL's blend modes, so
     * both bits are honest constants. */
    return ATMA_GFX_CAP_BLEND_ADD | ATMA_GFX_CAP_BLEND_BIAS;
}

void atma_gfx_layer_blend(u8 mode)
{
    switch (mode) {
    case ATMA_BLEND_OFF:
    case ATMA_BLEND_ADD:
    case ATMA_BLEND_BIAS:
        layer_blend_mode = mode;
        return;
    default:
        SDL_Log("atma: unknown blend mode %u", mode);
        return;
    }
}

void atma_gfx_init(void)
{
    const atma_platform_info *pi = atma_platform_info_get();

    palette_default();
    memset(sprites, 0, sizeof sprites);
    memset(tile_defs, 0, sizeof tile_defs);
    memset(tilemap_entries, 0, sizeof tilemap_entries);

    tilemap_enabled = 1;
    layer_blend_mode = ATMA_BLEND_OFF;

    window = SDL_CreateWindow("atma", pi->screen_w * SCALE_START,
                              pi->screen_h * SCALE_START,
                              SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!window) {
        SDL_Log("atma: could not create window: %s", SDL_GetError());
        return;
    }
    renderer = SDL_CreateRenderer(window, NULL);
    if (!renderer) {
        SDL_Log("atma: could not create renderer: %s", SDL_GetError());
        return;
    }
    screen = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                               SDL_TEXTUREACCESS_TARGET, pi->screen_w, pi->screen_h);
    if (!screen) {
        SDL_Log("atma: could not create %dx%d frame texture: %s",
                pi->screen_w, pi->screen_h, SDL_GetError());
        return;
    }

    tilemap_tex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                                SDL_TEXTUREACCESS_STREAMING,
                                ATMA_SCREEN_W, ATMA_SCREEN_H);
    if (!tilemap_tex) {
        SDL_Log("atma: could not create tilemap texture: %s", SDL_GetError());
        /* Roll screen back too: begin_frame reports liveness off the
         * screen texture, and a "live" run with no Layer 2 texture
         * would render nothing while erroring every frame. */
        SDL_DestroyTexture(screen);
        screen = NULL;
        return;
    }
    SDL_SetTextureScaleMode(tilemap_tex, SDL_SCALEMODE_NEAREST);
    SDL_SetTextureBlendMode(tilemap_tex, SDL_BLENDMODE_BLEND);

    SDL_SetTextureScaleMode(screen, SDL_SCALEMODE_NEAREST);
    l2_tex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                               SDL_TEXTUREACCESS_STREAMING,
                               pi->screen_w, pi->screen_h);
    if (!l2_tex) {
        SDL_Log("atma: could not create Layer 2 texture: %s", SDL_GetError());
        /* Roll the earlier textures back, like the tilemap branch above:
         * begin_frame reports liveness off the screen texture, and a
         * "live" run with no Layer 2 texture would render nothing while
         * erroring every frame. */
        SDL_DestroyTexture(tilemap_tex);
        tilemap_tex = NULL;
        SDL_DestroyTexture(screen);
        screen = NULL;
        return;
    }
    SDL_SetTextureScaleMode(l2_tex, SDL_SCALEMODE_NEAREST);
    SDL_SetRenderLogicalPresentation(renderer, pi->screen_w, pi->screen_h,
                                     SDL_LOGICAL_PRESENTATION_INTEGER_SCALE);
    SDL_SetRenderVSync(renderer, 1);
}

void atma_gfx_shutdown(void)
{
    int i;
    for (i = 0; i < ATMA_MAX_PATTERNS; ++i) {
        if (patterns[i]) SDL_DestroyTexture(patterns[i]);
        patterns[i] = NULL;
    }
    if (tilemap_tex) SDL_DestroyTexture(tilemap_tex);
    tilemap_tex = NULL;
    memset(pattern_live, 0, sizeof pattern_live);
    if (screen) SDL_DestroyTexture(screen);
    screen = NULL;
    if (l2_tex) SDL_DestroyTexture(l2_tex);
    l2_tex = NULL;
    if (renderer) SDL_DestroyRenderer(renderer);
    if (window) SDL_DestroyWindow(window);
    renderer = NULL;
    window = NULL;
}

void atma_host_toggle_fullscreen(void)
{
    if (!window) return;
    SDL_SetWindowFullscreen(window, !(SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN));
}

u8 atma_gfx_begin_frame(void)
{
    if (screen) SDL_SetRenderTarget(renderer, screen);
    return screen != NULL;
}

void atma_gfx_end_frame(void)
{
    if (!renderer || !screen) return;

    /* Palette edits take effect on the frame that draws with them, like
     * the Next resolving indices at render time. */
    palette_flush();

    /* The bottom of the composite: where tilemap, Layer 2 and sprites
     * are all transparent, the Next shows ULA-then-fallback-colour
     * (init writes fallback black). Host equivalent: clear the frame
     * target black before compositing, so transparent stacks show
     * black every frame instead of last frame's leftovers. */
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);

    /* ULA-equivalent content, if modeled. */
    if (layer_blend_mode == ATMA_BLEND_OFF) {
        layers_draw_in_order();
    } else {
        /* Blend scanout: one CPU pass composites the tilemap under
         * Layer 2 with the zxn's 3-bit math (blend_resolve) and resolves
         * straight into l2_tex, replacing the two-texture stack. */
        if (tilemap_enabled) tilemap_resolve();
        blend_resolve();
        SDL_RenderTexture(renderer, l2_tex, NULL, NULL);
        /* Blend uses the Next's special U+L blend priority; sprites remain
         * above that result, independent of the normal layer-order setting. */
        sprites_draw();
    }

    SDL_SetRenderTarget(renderer, NULL);
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    SDL_RenderTexture(renderer, screen, NULL, NULL);
    SDL_RenderPresent(renderer);
}

void atma_gfx_clear(u8 color)
{
    /* Fill the Layer 2 model, not whatever the render target happens to be:
     * a call from the game's init callback (before the first begin_frame)
     * must land in VRAM the display reads, like a Next Layer 2 fill. */
    if (!l2_tex) return;
    memset(l2_vram, color, sizeof l2_vram);
    l2_dirty = 1;
}

void atma_gfx_pixel(i16 x, i16 y, u8 color)
{
    /* Clip negatives before the array index, mirroring the zxn backend's
     * clip-before-unsigned guard: a negative coordinate would otherwise
     * index below l2_vram and corrupt whatever static sits there. */
    if (x < 0 || y < 0) return;
    if (!l2_tex || y >= ATMA_SCREEN_H || x >= ATMA_SCREEN_W) return;
    memset(&l2_vram[y * ATMA_SCREEN_W + x], color, 1);
    l2_dirty = 1;
}

void atma_gfx_hline(u8 y, u8 color)
{
    if (!l2_tex || y >= ATMA_SCREEN_H) return;
    memset(&l2_vram[y * ATMA_SCREEN_W], color, ATMA_SCREEN_W);
    l2_dirty = 1;
}

void atma_gfx_blit(i16 x, i16 y, u8 w, u8 h, const u8 *pixels)
{
    u16 row;
    i32 dst_y;
    i32 src_x;
    i32 dst_x;
    i32 count;
    i32 col;

    if (!l2_tex || !pixels || !w || !h) return;

    for (row = 0; row < h; ++row) {
        dst_y = (i32)y + (i32)row;
        if (dst_y < 0 || dst_y >= ATMA_SCREEN_H) continue;

        dst_x = (i32)x;
        src_x = 0;

        if (dst_x < 0) {
            src_x = -dst_x;
            dst_x = 0;
        }

        if (dst_x >= ATMA_SCREEN_W || src_x >= w) continue;

        count = (i32)w - src_x;
        if (count > ATMA_SCREEN_W - dst_x)
            count = ATMA_SCREEN_W - dst_x;
        if (count <= 0) continue;

        for (col = 0; col < count; ++col) {
            u8 color = pixels[row * w + src_x + col];
            if (color != 0) {
                l2_vram[(u16)dst_y * ATMA_SCREEN_W + dst_x + col] = color;
            }
        }
    }

    l2_dirty = 1;
}

void atma_gfx_mask(i16 x, i16 y, u8 w, u8 h, const u8 *mask, u8 ink)
{
    u16 row;
    u16 stride;
    i32 dst_y;
    i32 src_bit;
    i32 dst_x;
    i32 count;
    i32 col;

    if (!l2_tex || !mask || !w || !h) return;

    /* One packed byte per row for cells up to 8 wide; wider cells pack
     * to ceil(w/8) bytes per row. */
    stride = (u16)((w + 7) >> 3);

    for (row = 0; row < h; ++row) {
        dst_y = (i32)y + (i32)row;
        if (dst_y < 0 || dst_y >= ATMA_SCREEN_H) continue;

        dst_x = (i32)x;
        src_bit = 0;

        if (dst_x < 0) {
            src_bit = -dst_x;
            dst_x = 0;
        }

        if (dst_x >= ATMA_SCREEN_W || src_bit >= (i32)w) continue;

        count = (i32)w - src_bit;
        if (count > ATMA_SCREEN_W - dst_x)
            count = ATMA_SCREEN_W - dst_x;
        if (count <= 0) continue;

        for (col = 0; col < count; ++col) {
            i32 bit = src_bit + col;
            if (mask[row * stride + ((u32)bit >> 3)] & (0x80 >> (bit & 7))) {
                l2_vram[(u16)dst_y * ATMA_SCREEN_W + dst_x + col] = ink;
            }
        }
    }

    l2_dirty = 1;
}

void atma_gfx_sprite_set(u8 slot, i16 x, i16 y, u8 pattern, u8 flags)
{
    sprite_state *s;
    if (slot >= ATMA_MAX_SPRITES) return;
    s = &sprites[slot];
    s->x = x;
    s->y = y;
    s->pattern = pattern;
    s->flags = flags;
    s->visible = 1;
}

void atma_gfx_sprite_hide(u8 slot)
{
    if (slot < ATMA_MAX_SPRITES) sprites[slot].visible = 0;
}

void atma_gfx_palette_set(u8 index, u8 r, u8 g, u8 b)
{
    /* Entry 0 is the transparency key and engine-owned (see gfx.h);
     * refusing it here too keeps the failure identical on both backends. */
    if (index == 0) {
        SDL_Log("atma: palette entry 0 is reserved (transparency key)");
        return;
    }
    palette[index] = palette_quantize(r, g, b);
    /* Patterns hold indices, not colors: re-resolve them against the new
     * entry before the next frame draws. Host parity with the Next, where
     * this recolors every sprite using the index, instantly. */
    palette_dirty = 1;
}

int atma_gfx_pattern_set_indexed(u8 pattern, const u8 *pixels)
{
    SDL_Texture *t;

    if (!renderer) {
        SDL_Log("atma: pattern %u uploaded before gfx init", pattern);
        return -1;
    }
    if (!pixels) return -1;
    if (pattern >= ATMA_MAX_PATTERNS_8BIT) {
        SDL_Log("atma: pattern %u out of range (host stores 8-bit patterns "
                "like the Next: 0..%d)", pattern, ATMA_MAX_PATTERNS_8BIT - 1);
        return -1;
    }

    /* Stash the indexed bytes: the palette can change later, and the
     * pattern must re-resolve against it (palette hot-swap). */
    memcpy(pattern_bytes[pattern], pixels, ATMA_PATTERN_BYTES);

    t = patterns[pattern];
    if (!t) {
        t = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                              SDL_TEXTUREACCESS_STATIC, 16, 16);
        if (!t) {
            SDL_Log("atma: pattern %u texture creation failed: %s",
                    pattern, SDL_GetError());
            return -1;
        }
        SDL_SetTextureScaleMode(t, SDL_SCALEMODE_NEAREST);
        SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
        patterns[pattern] = t;
        pattern_w[pattern] = 16;
        pattern_h[pattern] = 16;
    }

    pattern_live[pattern] = 1;
    pattern_resolve(pattern);
    return 0;
}

int atma_gfx_tile_set(u8 tile, const u8 *pixels)
{
    if (!pixels) {
        SDL_Log("atma: tile %u upload requires pixel data", (unsigned)tile);
        return -1;
    }

    /* Preserve the ZXN's packed 4bpp tile format. The renderer can resolve
     * each nibble against the current palette and the map cell's offset. */
    memcpy(tile_defs[tile], pixels, ATMA_TILE_BYTES);
    return 0;
}

void atma_gfx_tilemap_cell(i16 col, i16 row, u16 entry)
{
    i32 map_x = (i32)col + ATMA_TILEMAP_RING;
    i32 map_y = (i32)row + ATMA_TILEMAP_RING;

    if (map_x < 0 || map_x >= ATMA_TILEMAP_W ||
        map_y < 0 || map_y >= ATMA_TILEMAP_H) {
        return;
    }

    tilemap_entries[map_y * ATMA_TILEMAP_W + map_x] = entry;
}

void atma_gfx_tilemap_enable(u8 on)
{
    tilemap_enabled = on != 0;
}

void atma_gfx_tilemap_cells(i16 col, i16 row, u8 w, u8 h, const u16 *entries)
{
    u16 src_row;

    if (!entries || !w || !h) return;

    for (src_row = 0; src_row < h; ++src_row) {
        i32 map_y = (i32)row + src_row + ATMA_TILEMAP_RING;
        i32 map_x = (i32)col + ATMA_TILEMAP_RING;
        i32 src_col = 0;
        i32 count;
        u16 cell;
        u16 dst_offset;
        const u16 *src;

        if (map_y < 0 || map_y >= ATMA_TILEMAP_H) continue;

        /* Clip the left edge, advancing the source start by the same amount. */
        if (map_x < 0) {
            src_col = -map_x;
            map_x = 0;
        }

        if (map_x >= ATMA_TILEMAP_W || src_col >= w) continue;

        count = (i32)w - src_col;
        if (count > ATMA_TILEMAP_W - map_x)
            count = ATMA_TILEMAP_W - map_x;
        if (count <= 0) continue;

        /* Keep the source stride equal to the original width, even when
         * clipping removes cells from the left or right edge. */
        src = entries + (u16)(src_row * w) + (u16)src_col;
        dst_offset = (u16)(map_y * ATMA_TILEMAP_W + map_x);

        for (cell = 0; cell < (u16)count; ++cell) {
            tilemap_entries[dst_offset + cell] = src[cell];
        }
    }
}

/**
 * \brief Paint the 40x32 window from the world at camera (\p cam_col,
 *        \p cam_row) — the host's whole streaming mechanism.
 *
 * There is nothing to stream: the renderer walks the world directly
 * (tilemap_resolve), so the cache here is the one the classic API
 * reads and writes. A repaint is a straight copy of the window's
 * patch, in map-local coordinates (ring offsets applied, per the
 * classic API's convention), clamped to the world's edges by the
 * world_at filler.
 */
void atma_tilemap_backend_repaint(u8 cam_col, u8 cam_row)
{
    u16 world_w = atma_tilemap_world_width();
    u16 world_h = atma_tilemap_world_height();
    i32 base_col = (i32)cam_col - ATMA_TILEMAP_RING;
    i32 base_row = (i32)cam_row - ATMA_TILEMAP_RING;
    i32 map_x;
    i32 map_y;

    if (!atma_tilemap_world_cells()) return;

    for (map_y = 0; map_y < ATMA_TILEMAP_H; ++map_y) {
        for (map_x = 0; map_x < ATMA_TILEMAP_W; ++map_x) {
            i32 wx = base_col + map_x;
            i32 wy = base_row + map_y;
            u16 entry = 0;

            if (wx >= 0 && wx < (i32)world_w &&
                wy >= 0 && wy < (i32)world_h) {
                entry = atma_tilemap_world_cells()
                            [(u32)wy * world_w + (u32)wx];
            }

            tilemap_entries[(u16)map_y * ATMA_TILEMAP_W + (u16)map_x] = entry;
        }
    }
}

/**
 * \brief Write one entry into the cached window — the streaming write.
 *
 * The cache is the only map state the host keeps (the renderer walks
 * it per frame), so a stream write is a plain store in map-local
 * coordinates.
 */
void atma_tilemap_backend_stream_cell(u8 map_col, u8 map_row, u16 entry)
{
    tilemap_entries[(u16)map_row * ATMA_TILEMAP_W + (u16)map_col] = entry;
}

/**
 * \brief Set the window's pixel scroll offset within the map surface.
 *
 * Same math as the classic no-world path, without the i16 input wrap:
 * core hands a 0..319 / 0..255 surface offset directly.
 */
void atma_tilemap_backend_scroll_hw(u16 px_x, u16 px_y)
{
    tilemap_scroll_x = px_x % (ATMA_TILEMAP_W * 8);
    tilemap_scroll_y = px_y % (ATMA_TILEMAP_H * 8);
}static u16 tilemap_wrap_scroll(i16 value, u16 extent)
{
    i32 wrapped = (i32)value % extent;
    if (wrapped < 0) wrapped += extent;
    return (u16)wrapped;
}

void atma_gfx_tilemap_scroll(i16 x, i16 y)
{
    /* With a world attached, the scroll offset belongs to the camera:
     * apply the request to it (centered, clamped at the map edge by
     * world_scroll), matching the zxn backend, and leave the window's
     * hardware offset alone. */
    if (atma_tilemap_world_cells()) {
        i32 cx = (i32)atma_tilemap_world_cam_col();
        i32 cy = (i32)atma_tilemap_world_cam_row();

        atma_gfx_tilemap_world_scroll(
            (u8)(cx + tilemap_wrap_scroll(x, ATMA_TILEMAP_W * 8)),
            (u8)(cy + tilemap_wrap_scroll(y, ATMA_TILEMAP_H * 8)));
        return;
    }

    tilemap_scroll_x = tilemap_wrap_scroll(
        x, ATMA_TILEMAP_W * 8);
    tilemap_scroll_y = tilemap_wrap_scroll(
        y, ATMA_TILEMAP_H * 8);
}