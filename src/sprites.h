#ifndef SPRITES_H
#define SPRITES_H

/*
 * sprites.h -- pixel-art sprites defined as text rows and drawn with SDL_RenderFillRect.
 *
 * Each sprite is an array of equal-length strings, one per pixel row:
 *   '.' or ' '  transparent
 *   '1'..'9'    palette index 0..8 (SDL_Color pal[]; it must cover the highest digit used)
 *
 *   static const char *const SHIP_ROWS[] = {
 *       "..1..",
 *       ".121.",
 *       "11121",
 *       ".1.1."
 *   };
 *   static const Sprite SHIP = { 5, 4, SHIP_ROWS };
 *   static const SDL_Color SHIP_PAL[2] = {
 *       { 238, 242, 255, 255 },   // '1'
 *       { 225, 60, 75, 255 }      // '2'
 *   };
 *   draw_sprite(ren, &SHIP, 320.0f, 600.0f, 4, SHIP_PAL);   // centered at (320, 600), 4 px per pixel
 *   draw_sprite_xy(ren, &SHIP, 16, 16, 2, SHIP_PAL);        // top-left corner at (16, 16)
 *
 * Horizontal runs of the same digit are merged into one rectangle (fast: a few
 * dozen draw calls per sprite). For animation keep two Sprite frames per state
 * (e.g. SPR_BEE[2]) and flip the index with time.
 */

#include <SDL2/SDL.h>
#include <math.h>

typedef struct {
    int w;
    int h;
    const char *const *rows;
} Sprite;

/* Draw with the top-left corner at integer (left, top); each sprite pixel is px x px screen pixels. */
static inline void draw_sprite_xy(SDL_Renderer *ren, const Sprite *s, int left, int top, int px,
                                  const SDL_Color *pal) {
    for (int r = 0; r < s->h; r++) {
        const char *row = s->rows[r];
        int c = 0;
        while (c < s->w) {
            char ch = row[c];
            if (ch < '1' || ch > '9') {
                c++;
                continue;
            }
            int run = 1;
            while (c + run < s->w && row[c + run] == ch) {
                run++;
            }
            const SDL_Color col = pal[ch - '1'];
            SDL_SetRenderDrawColor(ren, col.r, col.g, col.b, col.a);
            SDL_Rect rc = { left + c * px, top + r * px, run * px, px };
            SDL_RenderFillRect(ren, &rc);
            c += run;
        }
    }
}

/* Draw centered at float (cx, cy) -- convenient for entities with float positions. */
static inline void draw_sprite(SDL_Renderer *ren, const Sprite *s, float cx, float cy, int px,
                               const SDL_Color *pal) {
    int ox = (int)lroundf(cx - (float)(s->w * px) * 0.5f);
    int oy = (int)lroundf(cy - (float)(s->h * px) * 0.5f);
    draw_sprite_xy(ren, s, ox, oy, px, pal);
}

#endif /* SPRITES_H */
