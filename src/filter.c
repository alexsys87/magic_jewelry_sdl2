#include "filter.h"
#include "toast.h"
#include <stdio.h>
#include <string.h>

static FilterMode g_mode = FILTER_OFF;

static const char *FILTER_NAMES[FILTER_COUNT] = {
    "OFF",
    "LINEAR",
    "SHARP",
    "SCANLINES",
    "SCALE2X",
    "XBR2X",
    "CRT"
};

/* ------------------------------------------------------------------ pixel helpers */

static uint32_t get_px(const uint8_t *src, int w, int h, int x, int y)
{
    if (x < 0) x = 0;
    else if (x >= w) x = w - 1;
    if (y < 0) y = 0;
    else if (y >= h) y = h - 1;
    const uint8_t *p = src + ((size_t)y * (size_t)w + (size_t)x) * 3u;
    return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | (uint32_t)p[2];
}

static void put_px(uint8_t *dst, int dw, int x, int y, uint32_t rgb)
{
    uint8_t *p = dst + ((size_t)y * (size_t)dw + (size_t)x) * 3u;
    p[0] = (uint8_t)((rgb >> 16) & 0xFFu);
    p[1] = (uint8_t)((rgb >> 8) & 0xFFu);
    p[2] = (uint8_t)(rgb & 0xFFu);
}

static uint32_t blend_rgb(uint32_t a, uint32_t b, int wa, int wb)
{
    int sum = wa + wb;
    int ar = (int)((a >> 16) & 0xFFu), ag = (int)((a >> 8) & 0xFFu), ab = (int)(a & 0xFFu);
    int br = (int)((b >> 16) & 0xFFu), bg = (int)((b >> 8) & 0xFFu), bb = (int)(b & 0xFFu);
    uint32_t r = (uint32_t)((ar * wa + br * wb + sum / 2) / sum);
    uint32_t g = (uint32_t)((ag * wa + bg * wb + sum / 2) / sum);
    uint32_t bl = (uint32_t)((ab * wa + bb * wb + sum / 2) / sum);
    return (r << 16) | (g << 8) | bl;
}

/* Integer weighted YUV color distance (standard xBR metric). */
static int yuv_diff(uint32_t a, uint32_t b)
{
    if (a == b) return 0;
    int dr = (int)((a >> 16) & 0xFFu) - (int)((b >> 16) & 0xFFu);
    int dg = (int)((a >> 8) & 0xFFu) - (int)((b >> 8) & 0xFFu);
    int db = (int)(a & 0xFFu) - (int)(b & 0xFFu);
    int dy = (dr * 299 + dg * 587 + db * 114) / 1000;
    int du = (db - dy) * 493 / 1000;
    int dv = (dr - dy) * 877 / 1000;
    if (dy < 0) dy = -dy;
    if (du < 0) du = -du;
    if (dv < 0) dv = -dv;
    return 48 * dy + 7 * du + 6 * dv;
}

static int color_similar(uint32_t a, uint32_t b)
{
    if (a == b) return 1;
    int dr = (int)((a >> 16) & 0xFFu) - (int)((b >> 16) & 0xFFu);
    int dg = (int)((a >> 8) & 0xFFu) - (int)((b >> 8) & 0xFFu);
    int db = (int)(a & 0xFFu) - (int)(b & 0xFFu);
    if (dr < 0) dr = -dr;
    if (dg < 0) dg = -dg;
    if (db < 0) db = -db;
    return (dr <= 12 && dg <= 12 && db <= 12);
}

/* ------------------------------------------------------------------ 2x filters */

static void apply_nearest_2x(const uint8_t *src, int w, int h, uint8_t *dst)
{
    int dw = w * 2;
    for (int y = 0; y < h; y++) {
        const uint8_t *row_in = src + (size_t)y * (size_t)w * 3u;
        uint8_t *r0 = dst + (size_t)(y * 2) * (size_t)dw * 3u;
        uint8_t *r1 = r0 + (size_t)dw * 3u;
        for (int x = 0; x < w; x++) {
            uint8_t R = row_in[x * 3 + 0];
            uint8_t G = row_in[x * 3 + 1];
            uint8_t B = row_in[x * 3 + 2];
            int dx = x * 6;
            r0[dx + 0] = R; r0[dx + 1] = G; r0[dx + 2] = B;
            r0[dx + 3] = R; r0[dx + 4] = G; r0[dx + 5] = B;
            r1[dx + 0] = R; r1[dx + 1] = G; r1[dx + 2] = B;
            r1[dx + 3] = R; r1[dx + 4] = G; r1[dx + 5] = B;
        }
    }
}

static void apply_scanlines_2x(const uint8_t *src, int w, int h, uint8_t *dst)
{
    int dw = w * 2;
    for (int y = 0; y < h; y++) {
        const uint8_t *row_in = src + (size_t)y * (size_t)w * 3u;
        uint8_t *r0 = dst + (size_t)(y * 2) * (size_t)dw * 3u;
        uint8_t *r1 = r0 + (size_t)dw * 3u;
        for (int x = 0; x < w; x++) {
            uint8_t R = row_in[x * 3 + 0];
            uint8_t G = row_in[x * 3 + 1];
            uint8_t B = row_in[x * 3 + 2];
            /* Odd output rows are darkened to ~70% for CRT scanline depth. */
            uint8_t dR = (uint8_t)((R * 179) / 256);
            uint8_t dG = (uint8_t)((G * 179) / 256);
            uint8_t dB = (uint8_t)((B * 179) / 256);
            int dx = x * 6;
            r0[dx + 0] = R;  r0[dx + 1] = G;  r0[dx + 2] = B;
            r0[dx + 3] = R;  r0[dx + 4] = G;  r0[dx + 5] = B;
            r1[dx + 0] = dR; r1[dx + 1] = dG; r1[dx + 2] = dB;
            r1[dx + 3] = dR; r1[dx + 4] = dG; r1[dx + 5] = dB;
        }
    }
}

/* AdvMAME Scale2x (EPX). */
static void apply_scale2x(const uint8_t *src, int w, int h, uint8_t *dst)
{
    int dw = w * 2;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint32_t E = get_px(src, w, h, x, y);
            uint32_t B = get_px(src, w, h, x, y - 1);
            uint32_t D = get_px(src, w, h, x - 1, y);
            uint32_t F = get_px(src, w, h, x + 1, y);
            uint32_t H = get_px(src, w, h, x, y + 1);
            uint32_t e0 = E, e1 = E, e2 = E, e3 = E;
            if (B != H && D != F) {
                if (D == B) e0 = D;
                if (B == F) e1 = F;
                if (D == H) e2 = D;
                if (H == F) e3 = F;
            }
            put_px(dst, dw, x * 2,     y * 2,     e0);
            put_px(dst, dw, x * 2 + 1, y * 2,     e1);
            put_px(dst, dw, x * 2,     y * 2 + 1, e2);
            put_px(dst, dw, x * 2 + 1, y * 2 + 1, e3);
        }
    }
}

/* 2xBR quadrant rule (edge-direction + YUV distance heuristic). */
static void xbr_corner(uint32_t pe, uint32_t pf, uint32_t ph, uint32_t pi,
                       uint32_t pd, uint32_t pb, uint32_t pc, uint32_t pg,
                       uint32_t f4, uint32_t i4, uint32_t h5, uint32_t i5,
                       uint32_t *out_corner, uint32_t *out_right, uint32_t *out_down)
{
    if (pe == pf || pe == ph) return;

    int e = yuv_diff(pe, pc) + yuv_diff(pe, pg) + yuv_diff(pi, h5) + yuv_diff(pi, f4) + 4 * yuv_diff(ph, pf);
    int i = yuv_diff(ph, pd) + yuv_diff(ph, i5) + yuv_diff(pf, i4) + yuv_diff(pf, pb) + 4 * yuv_diff(pe, pi);

    if (e >= i) return;

    /* Corner belongs to the diagonal: pick the closer neighbor of F or H. */
    uint32_t px = (yuv_diff(pe, pf) <= yuv_diff(pe, ph)) ? pf : ph;
    int do_line = (!color_similar(pf, pg) && !color_similar(pf, pc) &&
                   !color_similar(ph, pc) && !color_similar(ph, pg)) ||
                  color_similar(pe, pi);

    int left = (yuv_diff(pf, pg) * 2 <= yuv_diff(ph, pc)) && !color_similar(pe, pg) && !color_similar(pc, pg);
    int up   = (yuv_diff(ph, pc) * 2 <= yuv_diff(pf, pg)) && !color_similar(pe, pc) && !color_similar(pg, pc);

    if (do_line && (left || up)) {
        if (left) {
            *out_down   = blend_rgb(*out_down,   px, 3, 1);
            *out_corner = blend_rgb(*out_corner, px, 1, 3);
        }
        if (up) {
            *out_right  = blend_rgb(*out_right,  px, 3, 1);
            *out_corner = blend_rgb(*out_corner, px, 1, 3);
        }
    } else {
        *out_corner = blend_rgb(*out_corner, px, 1, 1);
    }
}

static void apply_xbr2x(const uint8_t *src, int w, int h, uint8_t *dst)
{
    int dw = w * 2;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint32_t A1 = get_px(src, w, h, x - 1, y - 2);
            uint32_t B1 = get_px(src, w, h, x,     y - 2);
            uint32_t C1 = get_px(src, w, h, x + 1, y - 2);
            uint32_t A0 = get_px(src, w, h, x - 2, y - 1);
            uint32_t A  = get_px(src, w, h, x - 1, y - 1);
            uint32_t B  = get_px(src, w, h, x,     y - 1);
            uint32_t C  = get_px(src, w, h, x + 1, y - 1);
            uint32_t C4 = get_px(src, w, h, x + 2, y - 1);
            uint32_t D0 = get_px(src, w, h, x - 2, y);
            uint32_t D  = get_px(src, w, h, x - 1, y);
            uint32_t E  = get_px(src, w, h, x,     y);
            uint32_t F  = get_px(src, w, h, x + 1, y);
            uint32_t F4 = get_px(src, w, h, x + 2, y);
            uint32_t G0 = get_px(src, w, h, x - 2, y + 1);
            uint32_t G  = get_px(src, w, h, x - 1, y + 1);
            uint32_t H  = get_px(src, w, h, x,     y + 1);
            uint32_t I  = get_px(src, w, h, x + 1, y + 1);
            uint32_t I4 = get_px(src, w, h, x + 2, y + 1);
            uint32_t G5 = get_px(src, w, h, x - 1, y + 2);
            uint32_t H5 = get_px(src, w, h, x,     y + 2);
            uint32_t I5 = get_px(src, w, h, x + 1, y + 2);

            uint32_t e0 = E, e1 = E, e2 = E, e3 = E;
            /* bottom-right (e3) */
            xbr_corner(E, F, H, I, D, B, C, G, F4, I4, H5, I5, &e3, &e1, &e2);
            /* bottom-left (e2) */
            xbr_corner(E, H, D, G, B, F, I, A, H5, G5, D0, G0, &e2, &e3, &e0);
            /* top-left (e0) */
            xbr_corner(E, D, B, A, F, H, G, C, D0, A0, B1, A1, &e0, &e2, &e1);
            /* top-right (e1) */
            xbr_corner(E, B, F, C, H, D, A, I, B1, C1, F4, C4, &e1, &e0, &e3);

            put_px(dst, dw, x * 2,     y * 2,     e0);
            put_px(dst, dw, x * 2 + 1, y * 2,     e1);
            put_px(dst, dw, x * 2,     y * 2 + 1, e2);
            put_px(dst, dw, x * 2 + 1, y * 2 + 1, e3);
        }
    }
}

/* CRT: Scale2x base + gentle horizontal bloom + phosphor RGB mask + scanlines. */
static void apply_crt_2x(const uint8_t *src, int w, int h, uint8_t *dst)
{
    apply_scale2x(src, w, h, dst);
    int dw = w * 2;
    int dh = h * 2;
    for (int y = 0; y < dh; y++) {
        uint8_t *row = dst + (size_t)y * (size_t)dw * 3u;
        int scan = (y & 1) ? 186 : 255; /* odd rows ~73% brightness */
        int prev_r = row[0], prev_g = row[1], prev_b = row[2];
        for (int x = 0; x < dw; x++) {
            int cr = row[x * 3 + 0];
            int cg = row[x * 3 + 1];
            int cb = row[x * 3 + 2];
            int nx = (x + 1 < dw) ? x + 1 : x;
            int next_r = row[nx * 3 + 0];
            int next_g = row[nx * 3 + 1];
            int next_b = row[nx * 3 + 2];

            int r = (cr * 10 + prev_r + next_r) / 12;
            int g = (cg * 10 + prev_g + next_g) / 12;
            int b = (cb * 10 + prev_b + next_b) / 12;

            /* Soft two-column aperture grille tint. */
            if (x & 1) {
                r = (r * 242) / 256;
                g = (g * 255) / 256;
                b = (b * 242) / 256;
            } else {
                r = (r * 255) / 256;
                g = (g * 240) / 256;
                b = (b * 255) / 256;
            }

            r = (r * scan) / 255;
            g = (g * scan) / 255;
            b = (b * scan) / 255;

            prev_r = cr; prev_g = cg; prev_b = cb;
            row[x * 3 + 0] = (uint8_t)r;
            row[x * 3 + 1] = (uint8_t)g;
            row[x * 3 + 2] = (uint8_t)b;
        }
    }
}

/* ------------------------------------------------------------------ public API */

static void filter_show_toast(void)
{
    char buf[48];
    snprintf(buf, sizeof(buf), "FILTER: %s", filter_name(g_mode));
    toast_show(buf);
}

FilterMode filter_get(void)
{
    return g_mode;
}

void filter_set(FilterMode mode)
{
    if ((int)mode < 0 || (int)mode >= FILTER_COUNT) mode = FILTER_OFF;
    g_mode = mode;
}

void filter_cycle(int dir)
{
    int m = (int)g_mode + dir;
    if (m < 0) m = FILTER_COUNT - 1;
    if (m >= FILTER_COUNT) m = 0;
    g_mode = (FilterMode)m;
    filter_show_toast();
}

static int eq_ci(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = *a++, cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb) return 0;
    }
    return *a == *b;
}

bool filter_set_by_name(const char *name)
{
    if (!name) return false;
    for (int i = 0; i < FILTER_COUNT; i++) {
        if (eq_ci(name, FILTER_NAMES[i])) {
            g_mode = (FilterMode)i;
            return true;
        }
    }
    if (eq_ci(name, "sharp_bilinear") || eq_ci(name, "sharp-bilinear")) {
        g_mode = FILTER_SHARP_BILINEAR;
        return true;
    }
    if (eq_ci(name, "xbr")) {
        g_mode = FILTER_XBR2X;
        return true;
    }
    return false;
}

const char *filter_name(FilterMode mode)
{
    if ((int)mode < 0 || (int)mode >= FILTER_COUNT) return "OFF";
    return FILTER_NAMES[mode];
}

int filter_scale(FilterMode mode)
{
    return (mode == FILTER_OFF || mode == FILTER_LINEAR) ? 1 : 2;
}

bool filter_uses_linear(FilterMode mode)
{
    return (mode == FILTER_LINEAR || mode == FILTER_SHARP_BILINEAR || mode == FILTER_CRT);
}

bool filter_handle_event(const SDL_Event *ev)
{
    if (!ev || ev->type != SDL_KEYDOWN || ev->key.repeat) return false;
    if (ev->key.keysym.sym == SDLK_F2) {
        int dir = (ev->key.keysym.mod & KMOD_SHIFT) ? -1 : 1;
        filter_cycle(dir);
        return true;
    }
    return false;
}

void filter_apply_2x(FilterMode mode, const uint8_t *src, int w, int h, uint8_t *dst)
{
    switch (mode) {
    case FILTER_SHARP_BILINEAR:
        apply_nearest_2x(src, w, h, dst);
        break;
    case FILTER_SCANLINES:
        apply_scanlines_2x(src, w, h, dst);
        break;
    case FILTER_SCALE2X:
        apply_scale2x(src, w, h, dst);
        break;
    case FILTER_XBR2X:
        apply_xbr2x(src, w, h, dst);
        break;
    case FILTER_CRT:
        apply_crt_2x(src, w, h, dst);
        break;
    default:
        apply_nearest_2x(src, w, h, dst);
        break;
    }
}
