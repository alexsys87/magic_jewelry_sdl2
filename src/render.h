#ifndef RENDER_H
#define RENDER_H

/*
 * render.h -- picture builder and SDL frame renderer (Magic Jewelry).
 *
 * The indexed picture is assembled from the game state: the live tile map, palette and
 * sprite table are copied into a VideoState (pallete.h layout).  The SDL frame renderer
 * draws that picture at 1x/2x/4x with external mod pack hooks, applies software video
 * filters and uploads the RGB frame to the renderer:
 *   - ORIGINAL / 1x packs: 1x RGB frame; the 2x software filters work on it;
 *   - 2x / 4x HD packs: drawn directly in their resolution (no 2x software filter).
 *
 * theme is a game-chosen index matching modpack_init(themes, theme_count).
 */
#include <SDL2/SDL.h>
#include <stdbool.h>
#include "pallete.h"
#include "game.h"

/* Create upload surfaces (1x and 2x; the 4x surface is allocated on first use). */
bool render_init(SDL_Renderer *ren);
void render_shutdown(void);

/* Build the current picture from the game state and draw it into the renderer. */
void render_frame(SDL_Renderer *ren, const Game *g, int theme);

#endif /* RENDER_H */
