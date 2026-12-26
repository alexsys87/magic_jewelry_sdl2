#ifndef PALLETE_H
#define PALLETE_H

/*
 * pallete.h -- compact software tile/sprite renderer (header-only, C11, no SDL).
 *
 * Draws a 256x240 indexed video frame from extracted graphics data:
 *   tiles[8192]    8 KB of 8x8 tiles, 16 bytes per tile: 8 bytes low bits + 8 bytes
 *                  high bits, two banks of 256 tiles (bank 0 at +0, bank 1 at +4096);
 *   map[2048]      two horizontally adjacent 32x30 tile maps (first at +0, second at +1024);
 *                  each map has 64 palette-map bytes at +0x3C0 (2 bits per 2x2-tile block);
 *   colors[32]     eight 4-color palettes: 0..3 background, 4..7 sprites;
 *                  each entry is an index into VIDEO_RGB_TABLE;
 *   sprites[256]   64 sprite entries, 4 bytes each: Y, tile, attr, X; shown at Y+1;
 *                  attr bits 0..1 = palette (4..7), bit5 = behind background,
 *                  bit6 = horizontal flip, bit7 = vertical flip;
 *   flags          bit3 = sprite tile bank for 8x8 sprites, bit4 = background tile bank,
 *                  bit5 = tall 8x16 sprites;
 *   layers         bit0 = greyscale, bit3 = draw background, bit4 = draw sprites.
 *
 * Horizontal scroll 0..511 selects map A/B and wraps; vertical scroll wraps inside 240 px.
 * At most 8 sprites are drawn per scanline; background priority and flips are honoured.
 * The renderer is a plain software compositor: it has no CPU/core emulation, no
 * executable memory and no runtime file or cartridge access.
 */

#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#define VIDEO_W 256
#define VIDEO_H 240

typedef struct { uint8_t r, g, b; } Rgb8;

/* Standard 64-entry RGB palette for 2-bit tile graphics. */
static const Rgb8 VIDEO_RGB_TABLE[64] = {
    {102, 102, 102},
    {0, 42, 136},
    {20, 18, 167},
    {59, 0, 164},
    {92, 0, 126},
    {110, 0, 64},
    {108, 6, 0},
    {86, 29, 0},
    {51, 53, 0},
    {11, 72, 0},
    {0, 82, 0},
    {0, 79, 8},
    {0, 64, 77},
    {0, 0, 0},
    {0, 0, 0},
    {0, 0, 0},
    {173, 173, 173},
    {21, 95, 217},
    {66, 64, 255},
    {117, 39, 254},
    {160, 26, 204},
    {183, 30, 123},
    {181, 49, 32},
    {153, 78, 0},
    {107, 109, 0},
    {56, 135, 0},
    {12, 147, 0},
    {0, 143, 50},
    {0, 124, 141},
    {0, 0, 0},
    {0, 0, 0},
    {0, 0, 0},
    {255, 254, 255},
    {100, 176, 255},
    {146, 144, 255},
    {198, 118, 255},
    {243, 106, 255},
    {254, 110, 204},
    {254, 129, 112},
    {234, 158, 34},
    {188, 190, 0},
    {136, 216, 0},
    {92, 228, 48},
    {69, 224, 130},
    {72, 205, 222},
    {79, 79, 79},
    {0, 0, 0},
    {0, 0, 0},
    {255, 254, 255},
    {192, 223, 255},
    {211, 210, 255},
    {232, 200, 255},
    {251, 194, 255},
    {254, 196, 234},
    {254, 204, 197},
    {247, 216, 165},
    {228, 229, 148},
    {207, 239, 150},
    {189, 244, 171},
    {179, 243, 204},
    {181, 235, 242},
    {184, 184, 184},
    {0, 0, 0},
    {0, 0, 0},
};

typedef struct {
    uint8_t tiles[8192];
    uint8_t map[2048];
    uint8_t colors[32];
    uint8_t sprites[256];
    uint8_t flags;
    uint8_t layers;
} VideoState;

typedef struct {
    uint8_t color[VIDEO_H][VIDEO_W];   /* palette index 0..63 per pixel */
    uint8_t opaque[VIDEO_H][VIDEO_W];  /* 1 = visible tile/sprite pixel */
} VideoFrame;

static inline void video_init(VideoState *p) {
    memset(p, 0, sizeof(*p));
    p->layers = 0x1E; /* background + sprites enabled */
}

static inline Rgb8 video_rgb(uint8_t index) {
    return VIDEO_RGB_TABLE[index & 0x3F];
}

/* One 2bpp tile pixel: tile 0..255 in a tile bank, x/y 0..7 -> color 0..3. */
static inline uint8_t video_tile_pixel(const uint8_t *tiles, int bank, int tile, int x, int y) {
    int off = bank * 4096 + (tile & 0xFF) * 16;
    uint8_t lo = tiles[off + y];
    uint8_t hi = tiles[off + 8 + y];
    int bit = 7 - (x & 7);
    return (uint8_t)((((hi >> bit) & 1) << 1) | ((lo >> bit) & 1));
}

/* Palette number (0..3) for tile (tx, ty) inside one 32x30 tile map. */
static inline int video_attr_color(const uint8_t *map, int tx, int ty) {
    uint8_t attr = map[0x3C0 + (ty >> 2) * 8 + (tx >> 2)];
    int shift = ((ty & 2) ? 4 : 0) + ((tx & 2) ? 2 : 0);
    return (attr >> shift) & 3;
}

static inline void video_clear_frame(VideoFrame *f, uint8_t backdrop) {
    for (int y = 0; y < VIDEO_H; y++) {
        for (int x = 0; x < VIDEO_W; x++) {
            f->color[y][x] = backdrop & 0x3F;
            f->opaque[y][x] = 0;
        }
    }
}

static inline void video_draw_background(VideoFrame *f, const VideoState *p, int scroll_x, int scroll_y) {
    if ((p->layers & 0x08) == 0) {
        return;
    }
    int bank = (p->flags & 0x10) ? 1 : 0;
    int sy0 = ((scroll_y % VIDEO_H) + VIDEO_H) % VIDEO_H;
    for (int y = 0; y < VIDEO_H; y++) {
        int wy = (sy0 + y) % VIDEO_H;
        int ty = (wy >> 3) % 30;
        for (int x = 0; x < VIDEO_W; x++) {
            int wx = scroll_x + x;
            int mx = (wx >> 8) & 1;
            int tx = (wx >> 3) & 31;
            const uint8_t *map = p->map + mx * 0x400;
            int tile = map[ty * 32 + tx];
            int palette = video_attr_color(map, tx, ty);
            int c = video_tile_pixel(p->tiles, bank, tile, wx & 7, wy & 7);
            uint8_t color = (c == 0) ? p->colors[0] : p->colors[palette * 4 + c];
            if (p->layers & 0x01) {
                color &= 0x30;
            }
            f->color[y][x] = color & 0x3F;
            f->opaque[y][x] = (c != 0) ? 1 : 0;
        }
    }
}

static inline void video_draw_sprites(VideoFrame *f, const VideoState *p) {
    if ((p->layers & 0x10) == 0) {
        return;
    }
    int count[VIDEO_H];
    memset(count, 0, sizeof(count));
    int tall = (p->flags & 0x20) ? 1 : 0;
    int height = tall ? 16 : 8;
    for (int i = 0; i < 64; i++) {
        int sy0 = (int)p->sprites[i * 4] + 1;
        int tile = p->sprites[i * 4 + 1];
        int attr = p->sprites[i * 4 + 2];
        int sx0 = p->sprites[i * 4 + 3];
        if (sy0 >= VIDEO_H || sx0 >= VIDEO_W) {
            continue;
        }
        int bank;
        if (tall) {
            bank = tile & 1;
        } else {
            bank = (p->flags & 0x08) ? 1 : 0;
        }
        bool hflip = (attr & 0x40) != 0;
        bool vflip = (attr & 0x80) != 0;
        bool behind = (attr & 0x20) != 0;
        int palette = 4 + (attr & 3);
        for (int py = 0; py < height; py++) {
            int sy = sy0 + py;
            if (sy < 0 || sy >= VIDEO_H) {
                continue;
            }
            if (count[sy] >= 8) {
                continue;
            }
            count[sy]++;
            int row = vflip ? (height - 1 - py) : py;
            int tile_eff, row_in;
            if (tall) {
                tile_eff = (tile & 0xFE) + (row >= 8 ? 1 : 0);
                row_in = row & 7;
            } else {
                tile_eff = tile;
                row_in = row;
            }
            for (int px = 0; px < 8; px++) {
                int sx = sx0 + px;
                if (sx < 0 || sx >= VIDEO_W) {
                    continue;
                }
                int col = hflip ? (7 - px) : px;
                int c = video_tile_pixel(p->tiles, bank, tile_eff, col, row_in);
                if (c == 0) {
                    continue;
                }
                if (behind && f->opaque[sy][sx]) {
                    continue;
                }
                uint8_t color = p->colors[palette * 4 + c];
                if (p->layers & 0x01) {
                    color &= 0x30;
                }
                f->color[sy][sx] = color & 0x3F;
                f->opaque[sy][sx] = 1;
            }
        }
    }
}

static inline void video_draw_frame(VideoFrame *f, const VideoState *p, int scroll_x, int scroll_y) {
    video_clear_frame(f, p->colors[0]);
    video_draw_background(f, p, scroll_x, scroll_y);
    video_draw_sprites(f, p);
}

/* Convert VideoFrame to packed RGB24 (pitch = bytes per output row, >= VIDEO_W*3). */
static inline void video_frame_to_rgb(uint8_t *dst, int pitch, const VideoFrame *f, const VideoState *p) {
    int grey = (p->layers & 0x01) ? 1 : 0;
    for (int y = 0; y < VIDEO_H; y++) {
        uint8_t *row = dst + y * pitch;
        for (int x = 0; x < VIDEO_W; x++) {
            uint8_t c = f->color[y][x];
            if (grey) {
                c &= 0x30;
            }
            Rgb8 rgb = VIDEO_RGB_TABLE[c & 0x3F];
            row[x * 3] = rgb.r;
            row[x * 3 + 1] = rgb.g;
            row[x * 3 + 2] = rgb.b;
        }
    }
}

#endif /* PALLETE_H */
