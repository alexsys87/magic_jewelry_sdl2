#ifndef FILTER_H
#define FILTER_H

/*
 * Software pixel-art upscalers and retro display filters (zero external dependencies).
 * Works directly on an RGB24 software framebuffer (width x height) before SDL texture upload.
 *
 * Modes:
 *   OFF             original size, nearest-neighbour texture scaling
 *   LINEAR          original size, bilinear texture scaling
 *   SHARP_BILINEAR  2x nearest pixel-doubling + bilinear texture scaling
 *   SCANLINES       2x nearest + darkened odd rows (CRT scanlines)
 *   SCALE2X         2x AdvMAME Scale2x / EPX (edge-aware pixel art upscale)
 *   XBR2X           2xBR (YUV edge-direction smoothing, blends only near edges)
 *   CRT             Scale2x + horizontal bloom + phosphor mask + scanlines + linear scaling
 *
 * The 2x software modes (SHARP_BILINEAR..CRT) render into a 2x RGB buffer; OFF/LINEAR upload
 * the original 1x frame and let SDL scale the texture.  Switch live with F2 / Shift+F2 or start
 * with --filter <name> (off, linear, sharp, scanlines, scale2x, xbr2x, crt).
 */

#include <SDL2/SDL.h>
#include <stdbool.h>
#include <stdint.h>

typedef enum {
    FILTER_OFF = 0,
    FILTER_LINEAR,
    FILTER_SHARP_BILINEAR,
    FILTER_SCANLINES,
    FILTER_SCALE2X,
    FILTER_XBR2X,
    FILTER_CRT,
    FILTER_COUNT
} FilterMode;

/* Current selection and control. filter_cycle also shows a toast badge. */
FilterMode filter_get(void);
void filter_set(FilterMode mode);
void filter_cycle(int dir);
bool filter_set_by_name(const char *name);   /* case-insensitive; true if recognised */
const char *filter_name(FilterMode mode);

/* Software output scale needed by the mode (1 or 2) and preferred SDL texture scale mode. */
int filter_scale(FilterMode mode);
bool filter_uses_linear(FilterMode mode);

/* Handle F2 / Shift+F2 key presses (consumes the event). Returns true if consumed. */
bool filter_handle_event(const SDL_Event *ev);

/* Apply a 2x software filter from src (w x h RGB24) into dst (2w x 2h RGB24). */
void filter_apply_2x(FilterMode mode, const uint8_t *src, int w, int h, uint8_t *dst);

#endif /* FILTER_H */
