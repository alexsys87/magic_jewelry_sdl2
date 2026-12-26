#ifndef MODPACK_H
#define MODPACK_H

/*
 * External PNG/BMP/TGA tile-atlas mod packs (16 x 16 grid of tiles = 256 tiles per sheet).
 *
 * Layout under mods/<pack_name>/ (searched next to the exe, one level up, then CWD):
 *   <theme>/bg_p0.png .. bg_p3.png   - background tiles, one sheet per palette 0..3
 *   <theme>/spr_p0.png .. spr_p3.png - sprite tiles, one sheet per palette 0..3
 *   <theme>/bg.png, <theme>/spr.png  - fallback sheet for all palettes of that layer
 *   bg_p0.png .. bg_p3.png, spr_p0.png .. spr_p3.png   - generic (all themes)
 *   bg.png, spr.png                                    - generic (all themes, all palettes)
 *
 * Lookup priority (most specific first):
 *   <theme>/<layer>_p<pal>.png -> <theme>/<layer>.png -> <layer>_p<pal>.png -> <layer>.png
 * Missing sheets and transparent pixels fall back to the built-in tiles.
 *
 * Layers: 0 = background (tile bank 0 of the 8 KB tile data), 1 = sprites (bank 1).
 * Theme names are configured by the game at init (modpack_init) and used as directory names
 * inside a pack; the game passes the current theme index to modpack_draw_tile.
 *
 * Sheet sizes (square, RGBA; source tile is 8x8 px):
 *   128x128 -> 1x (8 px/tile)
 *   256x256 -> 2x (16 px/tile)
 *   512x512 -> 4x (32 px/tile)
 *
 * Switch live with F3 / Shift+F3 or start with --mod <name> (index 0 = "ORIGINAL").
 * Optional skip_mask (logical resolution, stride mask_w, non-zero = skip pixel) lets the
 * renderer clip a tile against background pixels or a per-scanline sprite limit.
 */

#include <SDL2/SDL.h>
#include <stdbool.h>
#include <stdint.h>

#define MODPACK_MAX_THEMES 8

/* Scan mods/ for available packs and remember the game's theme names.
 * themes == NULL or theme_count <= 0 => a single default theme named "main". */
void modpack_init(const char *const *themes, int theme_count);
void modpack_shutdown(void);

/* Selection control: index 0 = ORIGINAL, 1..count-1 = discovered mod packs (sorted by name). */
int modpack_count(void);
int modpack_get_index(void);
const char *modpack_current_name(void);
bool modpack_select_index(int idx);
bool modpack_select_by_name(const char *name);
void modpack_cycle(int dir);

/* Output scale factor required by the active pack: 1 (ORIGINAL or 1x), 2 (2x) or 4 (4x). */
int modpack_scale(void);

/* Handle F3 / Shift+F3 key presses. Returns true if consumed. */
bool modpack_handle_event(const SDL_Event *ev);

/* True if the active pack supplies a sheet for (theme, layer, pal_idx) with the full 256 tiles. */
bool modpack_has_sheet(int theme, int layer, int pal_idx);

/* True if logical pixel (col, row) in 0..7 of a tile is opaque in the active pack's sheet
 * (false when no sheet is available or the pixel is transparent). */
bool modpack_tile_opaque(int theme, int layer, int pal_idx, int tile, int col, int row);

/* Draw one 8x8 tile (scaled to dst_scale, RGB24 framebuffer dst of size dst_w x dst_h pixels)
 * from the active pack at logical screen position (x, y); clip_y >= 0 clips rows below it.
 * skip_mask (optional) is a logical-resolution byte mask: non-zero skips that pixel.
 * Returns true if a mod sheet supplied the tile, false if the caller should draw the
 * built-in tile instead. */
bool modpack_draw_tile(uint8_t *dst, int dst_w, int dst_h, int dst_scale,
                       int theme, int layer, int pal_idx, int tile,
                       int x, int y, int flip_h, int flip_v, int clip_y,
                       const uint8_t *skip_mask, int mask_w);

#endif /* MODPACK_H */
