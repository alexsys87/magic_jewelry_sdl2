#ifndef TOAST_H
#define TOAST_H

/*
 * Tiny on-screen badge (top-right corner, logical canvas coordinates) for transient
 * status messages such as "FILTER: CRT" or "MOD: my_pack".  Shown for ~2 seconds
 * (120 rendered frames).  Zero external dependencies: a compact 5x7 bitmap font.
 */

#include <SDL2/SDL.h>

/* Copy text into the badge and restart its 120-frame lifetime. NULL/empty hides it. */
void toast_show(const char *text);

/* Draw the badge (if visible) and advance its lifetime. Call once per frame after the game
 * image and overlays are drawn, before SDL_RenderPresent. screen_w/screen_h are logical size. */
void toast_draw(SDL_Renderer *ren, int screen_w, int screen_h);

/* Hide the badge immediately. */
void toast_clear(void);

#endif /* TOAST_H */
