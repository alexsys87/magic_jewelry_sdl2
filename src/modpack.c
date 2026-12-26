#include "modpack.h"
#include "toast.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#endif

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_BMP
#define STBI_ONLY_TGA
#define STBI_NO_STDIO
#include "stb_image.h"

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

#define MAX_MOD_PACKS  32
#define MAX_PACK_NAME  64
#define MAX_PATH_LEN   512
#define CAND_PATH_LEN  (MAX_PATH_LEN + MAX_PACK_NAME + 32)
#define MAX_SHEETS     64

static const char *LAYER_NAMES[2] = { "bg", "spr" };

typedef struct {
    uint8_t *rgba;    /* 4 bytes/pixel */
    int w, h;
    int tile_px;      /* w / 16 */
    int scale;        /* 1, 2, or 4 */
} ModSheet;

typedef struct {
    char name[MAX_PACK_NAME];
    char dir[MAX_PATH_LEN];
} ModPackEntry;

static ModPackEntry g_packs[MAX_MOD_PACKS];
static int g_pack_count = 0;
static int g_cur_idx = 0;       /* 0 = ORIGINAL */
static int g_active_scale = 1;

static char g_themes[MODPACK_MAX_THEMES][MAX_PACK_NAME];
static int g_theme_count = 1;

/* Loaded sheets for the active pack (deduplicated so shared fallbacks load once). */
static ModSheet g_sheets[MAX_SHEETS];
static char g_sheet_paths[MAX_SHEETS][MAX_PATH_LEN];
static int g_sheet_count = 0;

/* Fast lookup table: [theme][layer 0=bg,1=spr][pal 0..3] -> sheet pointer or NULL */
static const ModSheet *g_lut[MODPACK_MAX_THEMES][2][4];

/* ------------------------------------------------------------------ helpers */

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

static void copy_str(char *dst, size_t dst_sz, const char *src)
{
    if (dst_sz == 0) return;
    size_t n = strlen(src);
    if (n >= dst_sz) n = dst_sz - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static bool file_exists(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    fclose(f);
    return true;
}

static uint8_t *read_file_all(const char *path, size_t *out_size)
{
    *out_size = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz <= 0 || sz > 64 * 1024 * 1024L) { fclose(f); return NULL; }
    if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) { fclose(f); return NULL; }
    size_t got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if (got != (size_t)sz) { free(buf); return NULL; }
    *out_size = got;
    return buf;
}

static void clear_loaded_sheets(void)
{
    for (int i = 0; i < g_sheet_count; i++) {
        if (g_sheets[i].rgba) {
            stbi_image_free(g_sheets[i].rgba);
            g_sheets[i].rgba = NULL;
        }
        g_sheet_paths[i][0] = '\0';
    }
    g_sheet_count = 0;
    memset(g_lut, 0, sizeof(g_lut));
    g_active_scale = 1;
}

static const ModSheet *load_sheet_cached(const char *path)
{
    if (!path || !file_exists(path)) return NULL;
    for (int i = 0; i < g_sheet_count; i++) {
        if (strcmp(g_sheet_paths[i], path) == 0) return &g_sheets[i];
    }
    if (g_sheet_count >= MAX_SHEETS) return NULL;

    size_t fsz = 0;
    uint8_t *raw = read_file_all(path, &fsz);
    if (!raw) return NULL;

    int w = 0, h = 0, comp = 0;
    uint8_t *rgba = stbi_load_from_memory(raw, (int)fsz, &w, &h, &comp, 4);
    free(raw);
    if (!rgba) return NULL;

    /* Must be a 16x16 grid of square tiles: 128 (1x), 256 (2x) or 512 (4x) px per side. */
    if (w != h || (w != 128 && w != 256 && w != 512)) {
        stbi_image_free(rgba);
        return NULL;
    }

    int idx = g_sheet_count++;
    g_sheets[idx].rgba = rgba;
    g_sheets[idx].w = w;
    g_sheets[idx].h = h;
    g_sheets[idx].tile_px = w / 16;
    g_sheets[idx].scale = g_sheets[idx].tile_px / 8;
    copy_str(g_sheet_paths[idx], MAX_PATH_LEN, path);
    if (g_sheets[idx].scale > g_active_scale) {
        g_active_scale = g_sheets[idx].scale;
    }
    return &g_sheets[idx];
}

static void load_active_pack(int idx)
{
    clear_loaded_sheets();
    if (idx <= 0 || idx > g_pack_count) {
        g_cur_idx = 0;
        return;
    }
    g_cur_idx = idx;
    const char *dir = g_packs[idx - 1].dir;

    char cand[4][CAND_PATH_LEN];
    for (int theme = 0; theme < g_theme_count; theme++) {
        const char *theme_name = g_themes[theme];
        for (int layer = 0; layer < 2; layer++) {
            const char *lname = LAYER_NAMES[layer];
            for (int pal = 0; pal < 4; pal++) {
                snprintf(cand[0], CAND_PATH_LEN, "%s/%s/%s_p%d.png", dir, theme_name, lname, pal);
                snprintf(cand[1], CAND_PATH_LEN, "%s/%s/%s.png",    dir, theme_name, lname);
                snprintf(cand[2], CAND_PATH_LEN, "%s/%s_p%d.png",   dir, lname, pal);
                snprintf(cand[3], CAND_PATH_LEN, "%s/%s.png",       dir, lname);
                const ModSheet *sh = NULL;
                for (int k = 0; k < 4 && !sh; k++) {
                    sh = load_sheet_cached(cand[k]);
                }
                g_lut[theme][layer][pal] = sh;
            }
        }
    }
}

static int cmp_pack_name(const void *a, const void *b)
{
    const ModPackEntry *pa = (const ModPackEntry *)a;
    const ModPackEntry *pb = (const ModPackEntry *)b;
    return strcmp(pa->name, pb->name);
}

static void scan_mods_dir(const char *root)
{
#if defined(_WIN32)
    char pattern[MAX_PATH_LEN];
    snprintf(pattern, sizeof(pattern), "%s/*", root);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
        if (g_pack_count >= MAX_MOD_PACKS) break;
        bool dup = false;
        for (int i = 0; i < g_pack_count; i++) {
            if (eq_ci(g_packs[i].name, fd.cFileName)) { dup = true; break; }
        }
        if (dup) continue;
        ModPackEntry *e = &g_packs[g_pack_count++];
        copy_str(e->name, MAX_PACK_NAME, fd.cFileName);
        snprintf(e->dir, MAX_PATH_LEN, "%s/%s", root, fd.cFileName);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    (void)root;
#endif
}

static void show_mod_toast(void)
{
    char buf[80];
    snprintf(buf, sizeof(buf), "MOD: %s", modpack_current_name());
    toast_show(buf);
}

/* ------------------------------------------------------------------ public API */

void modpack_init(const char *const *themes, int theme_count)
{
    clear_loaded_sheets();
    g_pack_count = 0;
    g_cur_idx = 0;

    g_theme_count = 0;
    if (themes != NULL && theme_count > 0) {
        if (theme_count > MODPACK_MAX_THEMES) theme_count = MODPACK_MAX_THEMES;
        for (int i = 0; i < theme_count; i++) {
            if (themes[i] != NULL && themes[i][0] != '\0') {
                copy_str(g_themes[g_theme_count], MAX_PACK_NAME, themes[i]);
                g_theme_count++;
            }
        }
    }
    if (g_theme_count == 0) {
        copy_str(g_themes[0], MAX_PACK_NAME, "main");
        g_theme_count = 1;
    }

    char *base = SDL_GetBasePath();
    if (base) {
        char candidate[MAX_PATH_LEN];
        snprintf(candidate, sizeof(candidate), "%smods", base);
        scan_mods_dir(candidate);
        /* Also check the parent folder (useful when the exe lives in dist\). */
        snprintf(candidate, sizeof(candidate), "%s../mods", base);
        scan_mods_dir(candidate);
        SDL_free(base);
    }
    scan_mods_dir("mods");

    if (g_pack_count > 1) {
        qsort(g_packs, (size_t)g_pack_count, sizeof(g_packs[0]), cmp_pack_name);
    }
}

void modpack_shutdown(void)
{
    clear_loaded_sheets();
    g_pack_count = 0;
    g_cur_idx = 0;
}

int modpack_count(void)
{
    return g_pack_count + 1; /* index 0 = ORIGINAL */
}

int modpack_get_index(void)
{
    return g_cur_idx;
}

const char *modpack_current_name(void)
{
    if (g_cur_idx <= 0 || g_cur_idx > g_pack_count) return "ORIGINAL";
    return g_packs[g_cur_idx - 1].name;
}

bool modpack_select_index(int idx)
{
    if (idx < 0 || idx > g_pack_count) return false;
    load_active_pack(idx);
    return true;
}

bool modpack_select_by_name(const char *name)
{
    if (!name) return false;
    if (eq_ci(name, "original") || eq_ci(name, "orig") || eq_ci(name, "off")) {
        load_active_pack(0);
        return true;
    }
    for (int i = 0; i < g_pack_count; i++) {
        if (eq_ci(g_packs[i].name, name)) {
            load_active_pack(i + 1);
            return true;
        }
    }
    return false;
}

void modpack_cycle(int dir)
{
    int total = modpack_count();
    if (total <= 1) {
        show_mod_toast();
        return;
    }
    int next = g_cur_idx + dir;
    if (next < 0) next = total - 1;
    if (next >= total) next = 0;
    load_active_pack(next);
    show_mod_toast();
}

int modpack_scale(void)
{
    return g_active_scale;
}

bool modpack_handle_event(const SDL_Event *ev)
{
    if (!ev || ev->type != SDL_KEYDOWN || ev->key.repeat) return false;
    if (ev->key.keysym.sym == SDLK_F3) {
        int dir = (ev->key.keysym.mod & KMOD_SHIFT) ? -1 : 1;
        modpack_cycle(dir);
        return true;
    }
    return false;
}

bool modpack_has_sheet(int theme, int layer, int pal_idx)
{
    if (g_cur_idx <= 0 || theme < 0 || theme >= g_theme_count ||
        layer < 0 || layer > 1 || pal_idx < 0 || pal_idx >= 4) {
        return false;
    }
    const ModSheet *sh = g_lut[theme][layer][pal_idx];
    return sh != NULL && sh->rgba != NULL;
}

bool modpack_tile_opaque(int theme, int layer, int pal_idx, int tile, int col, int row)
{
    if (!modpack_has_sheet(theme, layer, pal_idx) || tile < 0 || tile >= 256) return false;
    if (col < 0 || col > 7 || row < 0 || row > 7) return false;
    const ModSheet *sh = g_lut[theme][layer][pal_idx];
    int tpx = sh->tile_px;
    int sx = (tile & 15) * tpx + col * sh->scale;
    int sy = (tile >> 4) * tpx + row * sh->scale;
    const uint8_t *sp = sh->rgba + ((size_t)sy * (size_t)sh->w + (size_t)sx) * 4u;
    return sp[3] != 0;
}

bool modpack_draw_tile(uint8_t *dst, int dst_w, int dst_h, int dst_scale,
                       int theme, int layer, int pal_idx, int tile,
                       int x, int y, int flip_h, int flip_v, int clip_y,
                       const uint8_t *skip_mask, int mask_w)
{
    if (g_cur_idx <= 0 || dst == NULL || dst_scale < 1 || theme < 0 || theme >= g_theme_count ||
        layer < 0 || layer > 1 || pal_idx < 0 || pal_idx >= 4 ||
        tile < 0 || tile >= 256) {
        return false;
    }
    const ModSheet *sh = g_lut[theme][layer][pal_idx];
    if (!sh || !sh->rgba) return false;
    if (sh->scale > dst_scale) return false; /* sheet is more detailed than the render buffer */

    int lw = dst_w / dst_scale;
    int lh = dst_h / dst_scale;
    int tpx = sh->tile_px;
    int base_sx = (tile & 15) * tpx;
    int base_sy = (tile >> 4) * tpx;
    int step = dst_scale / sh->scale;
    if (step < 1) step = 1;

    for (int row = 0; row < tpx; row++) {
        int ly = y + row / sh->scale;          /* logical screen pixel of this source row */
        if (ly < 0 || ly >= lh) continue;
        if (clip_y >= 0 && ly >= clip_y) continue;
        int sy = base_sy + (flip_v ? (tpx - 1 - row) : row);
        for (int col = 0; col < tpx; col++) {
            int lx = x + col / sh->scale;
            if (lx < 0 || lx >= lw) continue;
            if (skip_mask != NULL && mask_w > 0 && lx < mask_w &&
                skip_mask[(size_t)ly * (size_t)mask_w + (size_t)lx]) {
                continue;
            }
            int sx = base_sx + (flip_h ? (tpx - 1 - col) : col);
            const uint8_t *sp = sh->rgba + ((size_t)sy * (size_t)sh->w + (size_t)sx) * 4u;
            uint8_t a = sp[3];
            if (a == 0) continue;
            for (int dr = 0; dr < step; dr++) {
                int dy = y * dst_scale + row * step + dr;
                if (dy < 0 || dy >= dst_h) continue;
                uint8_t *dst_row = dst + (size_t)dy * (size_t)dst_w * 3u;
                for (int dc = 0; dc < step; dc++) {
                    int dx = x * dst_scale + col * step + dc;
                    if (dx < 0 || dx >= dst_w) continue;
                    uint8_t *dp = dst_row + (size_t)dx * 3u;
                    if (a == 255) {
                        dp[0] = sp[0]; dp[1] = sp[1]; dp[2] = sp[2];
                    } else {
                        int inv = 255 - a;
                        dp[0] = (uint8_t)((sp[0] * a + dp[0] * inv + 127) / 255);
                        dp[1] = (uint8_t)((sp[1] * a + dp[1] * inv + 127) / 255);
                        dp[2] = (uint8_t)((sp[2] * a + dp[2] * inv + 127) / 255);
                    }
                }
            }
        }
    }
    return true;
}
