/* Software picture builder + RGB frame renderer: game state -> VideoState -> RGB24
 * at 1x/2x/4x, external mod pack hooks, software video filters and SDL texture upload. */
#include "render.h"
#include "assets.h"
#include "filter.h"
#include "modpack.h"
#include "pallete.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static SDL_Texture *g_tex;      /* 256x240 upload surface (1x frame) */
static SDL_Texture *g_tex_2x;   /* 512x480 upload surface (2x frame or 2x filter output) */
static SDL_Texture *g_tex_4x;   /* 1024x960 upload surface (4x mod pack, allocated lazily) */
static uint8_t g_fb[VIDEO_W * VIDEO_H * 3];
static uint8_t g_fb_2x[VIDEO_W * 2 * VIDEO_H * 2 * 3];
static uint8_t *g_fb_4x;

static uint8_t *g_buf;          /* active render buffer (1x, 2x or 4x) */
static int g_bw, g_bh, g_scale;

static VideoState g_state;                  /* indexed picture for the current frame */
static const VideoState *g_v;
static int g_grey;
static int g_scroll_x, g_scroll_y;
static int g_theme;
static VideoFrame g_bgframe;                 /* built-in background composition */
static uint8_t g_opaque[VIDEO_H][VIDEO_W];  /* 1 = pixel already covered (background / drawn sprites) */
static uint8_t g_skip[VIDEO_H * VIDEO_W];    /* per-sprite skip mask for mod tile hooks */

/* Copy the game's live display state into the indexed renderer layout.  The picture starts
 * scroll_x pixels before the left edge of the first tile map; that leading strip comes from
 * the first map half, which is empty (tile 0 is blank), followed by the game's tile map in
 * the second half, as on the original display. */
static void build_state(const Game *g, VideoState *v)
{
    video_init(v);
    memcpy(v->tiles, TILE_DATA, sizeof(v->tiles));
    memset(v->map, 0, 1024);
    memcpy(v->map + 1024, g->map, 1024);
    memcpy(v->colors, g->palette, 32);
    memcpy(v->sprites, g->sprites, 256);
    v->flags = 0x00;  /* 8x8 sprites and background share tile bank 0 */
    v->layers = 0x1E; /* background + sprites enabled */
}

static void put_px(int x, int y, uint8_t color_index)
{
    if (x < 0 || x >= VIDEO_W || y < 0 || y >= VIDEO_H) return;
    Rgb8 rgb = video_rgb(color_index);
    int s = g_scale;
    if (s == 1) {
        uint8_t *p = g_buf + ((size_t)y * (size_t)g_bw + (size_t)x) * 3u;
        p[0] = rgb.r; p[1] = rgb.g; p[2] = rgb.b;
        return;
    }
    int base_x = x * s, base_y = y * s;
    for (int dy = 0; dy < s; dy++) {
        uint8_t *row = g_buf + ((size_t)(base_y + dy) * (size_t)g_bw + (size_t)base_x) * 3u;
        for (int dx = 0; dx < s; dx++) {
            row[dx * 3 + 0] = rgb.r;
            row[dx * 3 + 1] = rgb.g;
            row[dx * 3 + 2] = rgb.b;
        }
    }
}

/* Overlay the active mod pack's background tiles on top of the built-in background frame.
 * A cell whose (theme, layer 0, palette) sheet exists is replaced by the pack: fill the cell
 * with the backdrop colour first, then draw the mod tile (transparent pixels reveal backdrop). */
static void draw_bg_mod_tiles(void)
{
    const VideoState *v = g_v;
    if ((v->layers & 0x08) == 0) return;
    uint8_t backdrop = v->colors[0];
    if (g_grey) backdrop &= 0x30;

    for (int ty = 0; ty < 30; ty++) {
        for (int k = 0; k < 3; k++) {
            int origin_y = ty * 8 - g_scroll_y + k * 240;
            if (origin_y <= -8 || origin_y >= VIDEO_H) continue;
            for (int tg = g_scroll_x >> 3; ; tg++) {
                int origin_x = tg * 8 - g_scroll_x;
                if (origin_x >= VIDEO_W) break;
                int wx = tg * 8;
                int mx = (wx >> 8) & 1;
                int tx = (wx >> 3) & 31;
                const uint8_t *map = v->map + mx * 0x400;
                int tile = map[ty * 32 + tx];
                int pal = video_attr_color(map, tx, ty);
                if (!modpack_has_sheet(g_theme, 0, pal)) continue;

                for (int ry = 0; ry < 8; ry++) {
                    int sy = origin_y + ry;
                    if (sy < 0 || sy >= VIDEO_H) continue;
                    for (int rx = 0; rx < 8; rx++) {
                        int sx = origin_x + rx;
                        if (sx < 0 || sx >= VIDEO_W) continue;
                        put_px(sx, sy, backdrop);
                        g_opaque[sy][sx] = 0;
                    }
                }
                (void)modpack_draw_tile(g_buf, g_bw, g_bh, g_scale, g_theme, 0, pal, tile,
                                        origin_x, origin_y, 0, 0, -1, NULL, 0);
                for (int ry = 0; ry < 8; ry++) {
                    int sy = origin_y + ry;
                    if (sy < 0 || sy >= VIDEO_H) continue;
                    for (int rx = 0; rx < 8; rx++) {
                        int sx = origin_x + rx;
                        if (sx < 0 || sx >= VIDEO_W) continue;
                        if (modpack_tile_opaque(g_theme, 0, pal, tile, rx, ry)) g_opaque[sy][sx] = 1;
                    }
                }
            }
        }
    }
}

/* One 8x8 tile (already resolved to a 0..255 tile index / 0..3 palette for its layer). */
static void draw_tile(int layer, int bank, int tile, int x, int y, int pal,
                      int flip_h, int flip_v, const uint8_t *skip)
{
    if (modpack_draw_tile(g_buf, g_bw, g_bh, g_scale, g_theme, layer, pal, tile,
                          x, y, flip_h, flip_v, -1, skip, VIDEO_W)) {
        /* Record which screen pixels are now covered (used by later behind-priority sprites). */
        for (int row = 0; row < 8; row++) {
            int py = y + row;
            if (py < 0 || py >= VIDEO_H) continue;
            int sy = flip_v ? (7 - row) : row;
            for (int col = 0; col < 8; col++) {
                int px = x + col;
                if (px < 0 || px >= VIDEO_W) continue;
                if (skip != NULL && skip[(size_t)py * VIDEO_W + (size_t)px]) continue;
                int sx = flip_h ? (7 - col) : col;
                if (modpack_tile_opaque(g_theme, layer, pal, tile, sx, sy)) g_opaque[py][px] = 1;
            }
        }
        return;
    }
    for (int row = 0; row < 8; row++) {
        int py = y + row;
        if (py < 0 || py >= VIDEO_H) continue;
        int sy = flip_v ? (7 - row) : row;
        for (int col = 0; col < 8; col++) {
            int px = x + col;
            if (px < 0 || px >= VIDEO_W) continue;
            if (skip != NULL && skip[(size_t)py * VIDEO_W + (size_t)px]) continue;
            int sx = flip_h ? (7 - col) : col;
            int c = video_tile_pixel(g_v->tiles, bank, tile, sx, sy);
            if (c == 0) continue;
            uint8_t ci = (layer == 0) ? g_v->colors[pal * 4 + c] : g_v->colors[16 + pal * 4 + c];
            if (g_grey) ci &= 0x30;
            put_px(px, py, ci);
            g_opaque[py][px] = 1;
        }
    }
}

static void build_sprite_skip(int sx0, int sy0, int height, uint16_t allowed, int behind)
{
    memset(g_skip, 0, sizeof(g_skip));
    for (int row = 0; row < height; row++) {
        int sy = sy0 + row;
        if (sy < 0 || sy >= VIDEO_H) continue;
        bool row_ok = (allowed & (uint16_t)(1u << row)) != 0;
        for (int col = 0; col < 8; col++) {
            int sx = sx0 + col;
            if (sx < 0 || sx >= VIDEO_W) continue;
            if (!row_ok || (behind && g_opaque[sy][sx])) {
                g_skip[(size_t)sy * VIDEO_W + (size_t)sx] = 1;
            }
        }
    }
}

static void draw_sprites(void)
{
    const VideoState *v = g_v;
    if ((v->layers & 0x10) == 0) return;
    int tall = (v->flags & 0x20) ? 1 : 0;
    int height = tall ? 16 : 8;

    /* First pass: which screen rows each sprite may draw on (8 sprites per scanline limit). */
    uint16_t allowed[64];
    int count[VIDEO_H];
    memset(count, 0, sizeof(count));
    for (int i = 0; i < 64; i++) {
        uint16_t mask = 0;
        int sy0 = (int)v->sprites[i * 4] + 1;
        int sx0 = (int)v->sprites[i * 4 + 3];
        if (sy0 < VIDEO_H && sx0 < VIDEO_W) {
            for (int py = 0; py < height; py++) {
                int sy = sy0 + py;
                if (sy < 0 || sy >= VIDEO_H) continue;
                if (count[sy] < 8) {
                    count[sy]++;
                    mask |= (uint16_t)(1u << py);
                }
            }
        }
        allowed[i] = mask;
    }

    for (int i = 0; i < 64; i++) {
        int sy0 = (int)v->sprites[i * 4] + 1;
        int tile = v->sprites[i * 4 + 1];
        int attr = v->sprites[i * 4 + 2];
        int sx0 = v->sprites[i * 4 + 3];
        if (sy0 >= VIDEO_H || sx0 >= VIDEO_W) continue;
        uint16_t am = allowed[i];
        if (am == 0) continue;

        int hflip = (attr & 0x40) != 0;
        int vflip = (attr & 0x80) != 0;
        int behind = (attr & 0x20) != 0;
        int pal = attr & 3;
        uint16_t onscreen = 0;
        for (int py = 0; py < height; py++) {
            int sy = sy0 + py;
            if (sy >= 0 && sy < VIDEO_H) onscreen |= (uint16_t)(1u << py);
        }
        bool need_mask = behind || ((am & onscreen) != onscreen);
        const uint8_t *skip = NULL;
        if (need_mask) {
            build_sprite_skip(sx0, sy0, height, am, behind);
            skip = g_skip;
        }

        if (!tall) {
            int bank = (v->flags & 0x08) ? 1 : 0;
            draw_tile(1, bank, tile, sx0, sy0, pal, hflip, vflip, skip);
        } else {
            int bank = tile & 1;
            int base = tile & 0xFE;
            if (!vflip) {
                draw_tile(1, bank, base,     sx0, sy0,     pal, hflip, 0, skip);
                draw_tile(1, bank, base + 1, sx0, sy0 + 8, pal, hflip, 0, skip);
            } else {
                draw_tile(1, bank, base + 1, sx0, sy0,     pal, hflip, 1, skip);
                draw_tile(1, bank, base,     sx0, sy0 + 8, pal, hflip, 1, skip);
            }
        }
    }
}

bool render_init(SDL_Renderer *ren)
{
    if (ren == NULL) return false;
    g_tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGB24, SDL_TEXTUREACCESS_STREAMING, VIDEO_W, VIDEO_H);
    g_tex_2x = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGB24, SDL_TEXTUREACCESS_STREAMING, VIDEO_W * 2, VIDEO_H * 2);
    if (g_tex == NULL || g_tex_2x == NULL) {
        if (g_tex) { SDL_DestroyTexture(g_tex); g_tex = NULL; }
        if (g_tex_2x) { SDL_DestroyTexture(g_tex_2x); g_tex_2x = NULL; }
        return false;
    }
    return true;
}

void render_shutdown(void)
{
    if (g_tex_4x) { SDL_DestroyTexture(g_tex_4x); g_tex_4x = NULL; }
    if (g_fb_4x) { free(g_fb_4x); g_fb_4x = NULL; }
    if (g_tex_2x) { SDL_DestroyTexture(g_tex_2x); g_tex_2x = NULL; }
    if (g_tex) { SDL_DestroyTexture(g_tex); g_tex = NULL; }
    g_buf = NULL;
    g_v = NULL;
}

void render_frame(SDL_Renderer *ren, const Game *g, int theme)
{
    if (ren == NULL || g == NULL || g_tex == NULL) return;
    build_state(g, &g_state);
    g_v = &g_state;
    g_theme = theme;
    g_grey = (g_state.layers & 0x01) ? 1 : 0;
    g_scroll_x = ((g->scroll_x & 0xFF) % 512 + 512) % 512;
    g_scroll_y = (((g->scroll_y & 0xFF) % VIDEO_H) + VIDEO_H) % VIDEO_H;

    /* Choose the render scale: high-resolution mod packs render directly at 2x or 4x. */
    int ms = modpack_scale();
    if (ms >= 4) {
        if (g_fb_4x == NULL) {
            g_fb_4x = (uint8_t *)malloc((size_t)(VIDEO_W * 4) * (size_t)(VIDEO_H * 4) * 3u);
        }
        if (g_tex_4x == NULL) {
            g_tex_4x = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGB24, SDL_TEXTUREACCESS_STREAMING,
                                         VIDEO_W * 4, VIDEO_H * 4);
        }
        if (g_fb_4x != NULL && g_tex_4x != NULL) {
            g_scale = 4; g_bw = VIDEO_W * 4; g_bh = VIDEO_H * 4; g_buf = g_fb_4x;
        } else {
            g_scale = 2; g_bw = VIDEO_W * 2; g_bh = VIDEO_H * 2; g_buf = g_fb_2x;
        }
    } else if (ms == 2 && g_tex_2x != NULL) {
        g_scale = 2; g_bw = VIDEO_W * 2; g_bh = VIDEO_H * 2; g_buf = g_fb_2x;
    } else {
        g_scale = 1; g_bw = VIDEO_W; g_bh = VIDEO_H; g_buf = g_fb;
    }

    /* Background: built-in composition via the indexed renderer, then mod pack overlay. */
    video_clear_frame(&g_bgframe, g_state.colors[0]);
    video_draw_background(&g_bgframe, &g_state, g_scroll_x, g_scroll_y);
    for (int y = 0; y < VIDEO_H; y++) {
        for (int x = 0; x < VIDEO_W; x++) {
            put_px(x, y, g_bgframe.color[y][x]);
            g_opaque[y][x] = g_bgframe.opaque[y][x];
        }
    }
    if (modpack_get_index() != 0) draw_bg_mod_tiles();

    /* Sprites (built-in pixels or mod pack sheets, behind-priority and 8/line limit). */
    draw_sprites();

    /* Upload the frame, applying a 2x software filter when the frame itself is 1x. */
    FilterMode fm = filter_get();
    SDL_ScaleMode sm = filter_uses_linear(fm) ? SDL_ScaleModeLinear : SDL_ScaleModeNearest;
    SDL_Texture *use_tex = g_tex;
    if (g_scale == 4 && g_tex_4x != NULL) {
        SDL_UpdateTexture(g_tex_4x, NULL, g_fb_4x, VIDEO_W * 4 * 3);
        use_tex = g_tex_4x;
    } else if (g_scale == 2 && g_tex_2x != NULL) {
        SDL_UpdateTexture(g_tex_2x, NULL, g_fb_2x, VIDEO_W * 2 * 3);
        use_tex = g_tex_2x;
    } else if (filter_scale(fm) == 2 && g_tex_2x != NULL) {
        filter_apply_2x(fm, g_fb, VIDEO_W, VIDEO_H, g_fb_2x);
        SDL_UpdateTexture(g_tex_2x, NULL, g_fb_2x, VIDEO_W * 2 * 3);
        use_tex = g_tex_2x;
    } else {
        SDL_UpdateTexture(g_tex, NULL, g_fb, VIDEO_W * 3);
    }
    SDL_SetTextureScaleMode(use_tex, sm);
    SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
    SDL_RenderClear(ren);
    SDL_RenderCopy(ren, use_tex, NULL, NULL);
}
