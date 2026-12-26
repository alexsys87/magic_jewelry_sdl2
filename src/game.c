/*
 * game.c -- Magic Jewelry game logic (no SDL, no rendering).
 *
 * The routines below follow the original program flow step by step: the same 8-bit
 * and BCD arithmetic, the same tables and the same order of operations.  Blocking
 * waits of the original are resumed across frames by the small state machine in
 * main_step().  The per-button press latches double as "held since press" flags:
 * they select the rotate mode (select held swaps top/bottom), enable soft drop while
 * down is held and drive the direction auto-repeat.
 */
#include "game.h"
#include "assets.h"
#include <string.h>

/* ------------------------------------------------------------------ helpers */

/* Map/color port: writes go to the first tile map or the live palette. */
static uint8_t vram_inc(const Game *g) { return (uint8_t)((g->ppu_ctrl & 0x04) ? 32 : 1); }

static void vram_write(Game *g, uint16_t addr, uint8_t val)
{
    addr &= 0x3FFF;
    if (addr >= 0x3F00 && addr < 0x3F20) {
        g->palette[addr & 0x1F] = val;
        return;
    }
    if (addr >= 0x2000 && addr < 0x3000) {
        g->map[addr & 0x3FF] = val;   /* the second map mirrors the first one */
    }
}

static uint8_t vram_read(const Game *g, uint16_t addr)
{
    addr &= 0x3FFF;
    if (addr < 0x2000) return TILE_DATA[addr & 0x1FFF];
    if (addr < 0x3000) {
        if (addr < 0x2800) return g->map[addr & 0x3FF];
        return 0;                     /* second map (base 3 wraps to 1) stays empty */
    }
    if (addr >= 0x3F00 && addr < 0x3F20) return g->palette[addr & 0x1F];
    return 0;
}

static void ppu_set_addr(Game *g, uint16_t addr)
{
    g->vram_addr = (uint16_t)(addr & 0x7FFF);
}

static void ppu_data_write(Game *g, uint8_t val)
{
    vram_write(g, g->vram_addr, val);
    g->vram_addr = (uint16_t)((g->vram_addr + vram_inc(g)) & 0x7FFF);
}

static uint8_t ppu_data_read(Game *g)
{
    uint8_t v = vram_read(g, g->vram_addr);
    g->vram_addr = (uint16_t)((g->vram_addr + vram_inc(g)) & 0x7FFF);
    return v;
}

/* Fill pages*256 + rem bytes of val through the data port (inline helper EFA2). */
static void ef_fill(Game *g, uint8_t val, uint16_t dst, uint8_t rem, uint8_t pages)
{
    ppu_set_addr(g, dst);
    for (int p = 0; p < pages; p++) {
        for (int i = 0; i < 256; i++) ppu_data_write(g, val);
    }
    for (int i = 0; i < rem; i++) ppu_data_write(g, val);
}

/* Copy a table into the map through the data port (inline helper EF4A). */
static void map_put(Game *g, uint16_t dst, const uint8_t *src, int len)
{
    ppu_set_addr(g, dst);
    for (int i = 0; i < len; i++) ppu_data_write(g, src[i]);
}

/* ------------------------------------------------------------------ sound events */

static void sfx_event(Game *g, int id)
{
    g->sfx_events |= (uint8_t)(1u << id);
    g->sfx_total[id]++;
}

/* ------------------------------------------------------------------ random numbers */

/* EFF0: 16-bit generator; returns the high byte of the new state (also copied to
 * scratch0/scratch1, which the original reads from $0000/$0001). */
static uint8_t rng_next(Game *g)
{
    uint8_t old_lo = g->rng_lo, old_hi = g->rng_hi;
    uint16_t s = (uint16_t)(((uint16_t)old_hi << 8) | old_lo);
    uint16_t s2 = (uint16_t)(s << 2);
    uint16_t t = (uint16_t)((s2 & 0xFF) + old_lo);
    uint8_t lo = (uint8_t)t;
    uint8_t hi = (uint8_t)(((s2 >> 8) & 0xFF) + old_hi + (t >> 8));
    uint8_t b_lo = lo, b_hi = hi;
    uint16_t s4 = (uint16_t)((((uint16_t)hi << 8) | lo) << 4);
    t = (uint16_t)((s4 & 0xFF) + b_lo);
    lo = (uint8_t)t;
    hi = (uint8_t)(((s4 >> 8) & 0xFF) + b_hi + (t >> 8));
    uint8_t m1 = (uint8_t)(old_lo << 1);
    uint8_t m2 = (uint8_t)(m1 << 4);
    uint8_t add = (uint8_t)(m2 + m1);
    add = (uint8_t)(add + (uint8_t)(m2 << 1));
    hi = (uint8_t)(hi + add);
    t = (uint16_t)(lo + 0x19);
    lo = (uint8_t)t;
    hi = (uint8_t)(hi + 0x36 + (t >> 8));
    g->rng_lo = lo;
    g->rng_hi = hi;
    g->scratch0 = lo;
    g->scratch1 = hi;
    return hi;
}

/* E90D: draw the next piece's three colors and mark the preview for redraw. */
static void e90d(Game *g)
{
    for (int i = 3; i >= 1; i--) {
        uint8_t v = (uint8_t)(rng_next(g) & 7);
        if (v == 0) v = 1;
        if (v == 7) v = 5;
        g->preview[i - 1] = v;
        if (i == 1) g->preview_flag = v;
    }
}

/* ------------------------------------------------------------------ digits / sprite digits */

/* E92D: add digit group at x into group at y (8 BCD digits, least significant first). */
static void e92d(Game *g, uint8_t x, uint8_t y)
{
    uint8_t carry = 0;
    for (int i = 0; i < 8; i++) {
        unsigned s = (unsigned)g->digits[x + i] + (unsigned)g->digits[y + i] + carry;
        if (s >= 10) { s -= 10; carry = 1; } else { carry = 0; }
        g->digits[x + i] = (uint8_t)s;
    }
}

/* E946: copy a digit group into sprite tile bytes, one sprite every 4 bytes. */
static void e946(Game *g, uint8_t x, uint8_t y)
{
    for (;;) {
        g->sprites[y] = (uint8_t)(g->digits[x] | 0xD0);
        y = (uint8_t)(y + 4);
        x--;
        if ((x & 7) == 7) break;
    }
}

/* ------------------------------------------------------------------ piece helpers */

/* EB39: board index of the piece's top cell. */
static uint8_t eb39(const Game *g)
{
    uint8_t x = (uint8_t)((uint8_t)(g->piece_row << 3) | g->piece_col);
    return (uint8_t)(x + 1);
}

/* EB43: draw the piece into the board. */
static void eb43(Game *g)
{
    uint8_t x = eb39(g);
    g->board[x] = g->top;
    g->board[x + 8] = g->mid;
    g->board[x + 16] = g->bot;
}

/* EB56: erase the piece from the board. */
static void eb56(Game *g)
{
    uint8_t x = eb39(g);
    g->board[x] = 0;
    g->board[x + 8] = 0;
    g->board[x + 16] = 0;
}

/* ------------------------------------------------------------------ tile-cell queue helpers */

/* EE09: four cell tiles for a jewel color. */
static void ee09(Game *g, uint8_t y, uint8_t color)
{
    uint8_t a = (uint8_t)((uint8_t)(color << 2) | 0xE0);
    g->q_data[y] = a;
    g->q_data[y + 1] = (uint8_t)(a ^ 1);
    g->q_data[y + 2] = (uint8_t)(a ^ 2);
    g->q_data[y + 3] = (uint8_t)(a ^ 3);
}

/* EE1F: four map addresses of the 2x2 cell at 16-bit address lo:hi. */
static void ee1f(Game *g, uint8_t y, uint8_t lo, uint8_t hi)
{
    for (int x = 3; x >= 0; x--, y++) {
        g->q_lo[y] = (uint8_t)(lo + ATTR_OFFSETS[x]);
        g->q_hi[y] = hi;
    }
}

/* EE3C: update one attribute byte (shadow + queue entry y+4) for the cell at lo:hi. */
static void ee3c(Game *g, uint8_t y, uint8_t color, uint8_t lo, uint8_t hi)
{
    uint8_t t10 = (uint8_t)(lo >> 1);
    uint8_t t6 = (uint8_t)((lo >> 2) & 7);
    uint8_t t11 = lo;
    uint8_t a = hi;
    for (int i = 0; i < 6; i++) {
        uint8_t c = (uint8_t)(a & 1);
        a >>= 1;
        t11 = (uint8_t)((t11 >> 1) | (c << 7));
    }
    a = (uint8_t)(t11 >> 1);
    a &= 7;
    a = (uint8_t)(a << 3);
    a |= t6;
    uint8_t idx = a;                       /* attribute byte index 0..63 */
    g->q_lo[y + 4] = (uint8_t)(idx + 0xC0);
    g->q_hi[y + 4] = 0x23;
    uint8_t attr = ATTR_MASKS[color & 7];
    uint8_t msk = 0xFC;
    if (t10 & 1) {
        for (int i = 0; i < 2; i++) {
            attr = (uint8_t)(attr << 1);
            msk = (uint8_t)((msk << 1) | 1);
        }
    }
    if (t11 & 1) {
        for (int i = 0; i < 4; i++) {
            attr = (uint8_t)(attr << 1);
            msk = (uint8_t)((msk << 1) | 1);
        }
    }
    uint8_t sh = (uint8_t)((g->attr_shadow[idx] & msk) | attr);
    g->attr_shadow[idx] = sh;
    g->q_data[y + 4] = sh;
    g->q_count = (uint8_t)(y + 5);
}

/* One full cell (4 tiles + attribute) appended to the pending queue. */
static void queue_cell(Game *g, uint8_t color, uint16_t addr)
{
    uint8_t y = g->q_count;
    uint8_t lo = (uint8_t)(addr & 0xFF), hi = (uint8_t)(addr >> 8);
    ee09(g, y, color);
    ee1f(g, y, lo, hi);
    ee3c(g, y, color, lo, hi);
}

/* ------------------------------------------------------------------ board build pieces */

/* E246: zero the work area at $0200..$07EB (sprites, board buffers, queues, ...) and
 * copy the six tile rows at $0080..$00DF used by the title pattern. */
static void e246(Game *g)
{
    memset(g->sprites, 0, sizeof(g->sprites));
    memset(g->prev_board, 0, sizeof(g->prev_board));
    memset(g->board, 0, sizeof(g->board));
    memset(g->mask, 0, sizeof(g->mask));
    memset(g->temp, 0, sizeof(g->temp));
    memset(g->attr_shadow, 0, sizeof(g->attr_shadow));
    memset(g->q_hi, 0, sizeof(g->q_hi));
    memset(g->q_lo, 0, sizeof(g->q_lo));
    memset(g->title_tiles, 0, sizeof(g->title_tiles));
    memcpy(g->title_tiles, &TILE_DATA[0x80], 96);
}

/* E267: clear game flags and mark the playable columns of the previous-board copy. */
static void e267(Game *g)
{
    g->title_flag = 0;
    g->pause = 0;
    g->q_count = 0;
    for (int x = 0; x < 128; x++) {
        uint8_t c = (uint8_t)(x & 7);
        if (c != 0 && c != 7) g->prev_board[x] = 0xFF;
    }
}

static void spawn_piece(Game *g);
static void play_loop(Game *g);
static void chain_step(Game *g);
static void go_fill_step(Game *g);

/* E58B: place a fresh piece in the middle column at the top of the board. */
static void spawn_piece(Game *g)
{
    g->piece_row = 0;
    g->land_row = 0;
    g->piece_col = 3;
    eb43(g);
    g->fall_reload = g->speed;
    g->fall_timer = 0;
    g->down_held = 0;
    g->das[0] = 0;
    g->das[1] = 0;
    g->piece_total++;
}

/* ------------------------------------------------------------------ scan / clear / gravity */

/* E95A: mark all cells that belong to a line of three or more equal colors. */
static void e95a(Game *g)
{
    memset(g->mask, 0, sizeof(g->mask));
    int x = 9;
    for (int row = 0; row < 0x0E; row++) {
        for (int cell = 0; cell < 6; cell++, x++) {
            uint8_t v = g->board[x];
            if (v == g->board[x - 1] && v == g->board[x + 1]) {
                g->mask[x] = v; g->mask[x - 1] = v; g->mask[x + 1] = v;
            }
            if (v == g->board[x - 8] && v == g->board[x + 8]) {
                g->mask[x] = v; g->mask[x - 8] = v; g->mask[x + 8] = v;
            }
            if (v == g->board[x - 9] && v == g->board[x + 9]) {
                g->mask[x] = v; g->mask[x - 9] = v; g->mask[x + 9] = v;
            }
            if (v == g->board[x - 7] && v == g->board[x + 7]) {
                g->mask[x] = v; g->mask[x - 7] = v; g->mask[x + 7] = v;
            }
        }
        x += 2; /* skip the right sentinel column */
    }
}

/* EAB5: count the marked cells; optionally blink (work_1a >= 11) or cycle their colors. */
static void eab5(Game *g)
{
    uint8_t prev = g->last_mask_val;
    g->match_count = 0;
    for (int x = 0; x < 128; x++) {
        uint8_t m = g->mask[x];
        if (m == 0) continue;
        g->last_mask_val = m;
        g->match_count++;
        if (prev == 0) continue;
        if (g->work_1a >= 0x0B) {
            g->board[x] = (g->board[x] != 0) ? 0 : m;
        } else {
            uint8_t y = (uint8_t)(g->board[x] + 1);
            if (y >= 7) y = 1;
            g->board[x] = y;
        }
    }
}

/* EAF1: drop all cells that are not marked down to the bottom of their column. */
static void eaf1(Game *g)
{
    memset(g->temp, 0, sizeof(g->temp));
    int base = 0x76;
    for (int c = 0; c < 6; c++, base--) {
        int x = base, y = base;
        for (int r = 0; r < 0x0E; r++) {
            if (g->mask[x] == 0) {
                g->temp[y] = g->board[x];
                y -= 8;
            }
            x -= 8;
        }
    }
    memcpy(g->board, g->temp, 128);
}

/* Level-up checksum: sum of the data bytes $E002..$FDFF must match the two header bytes. */
static bool level_checksum_ok(void)
{
    uint16_t sum = 0;
    for (int i = 0x002; i < 0x1E00; i++) sum = (uint16_t)(sum + DATA_E000[i]);
    return sum == (uint16_t)(DATA_E000[0] | ((uint16_t)DATA_E000[1] << 8));
}

/* Scoring loop of the clear routine (EA0F..EA37). */
static void e9e9_scoring(Game *g)
{
    for (;;) {
        e92d(g, DIG_ACC, DIG_MULT);
        if (g->match_count >= 4) {
            int n = g->match_count - 3;
            do {
                e92d(g, DIG_ACC, DIG_MULT);
                n--;
            } while (n != 0);
        }
        g->seventy++;
        e92d(g, DIG_JEWELRY, DIG_SCRATCH);
        g->match_count--;
        if (g->match_count == 0) break;
    }
}

/* Popup sprite x positions while the clear animation runs (EA60..EA7C). */
static void anim_update_popup(Game *g)
{
    uint8_t a = (uint8_t)(g->popup_offset + 0x55);
    for (int x = 0x3C; x < 0x50; x += 4) {
        if (a < 0x55) g->sprites[x] = 0; /* Y byte 0: hidden */
        g->sprites[x + 3] = a;           /* X byte */
        a = (uint8_t)(a + 8);
    }
}

/* ------------------------------------------------------------------ game-over fill */

static void go_fill_step(Game *g)
{
    for (;;) {
        if (g->go_wait) {
            if (g->anim_counter >= 2) {
                g->go_wait = 0;
                g->gameover_y--;
                if (g->gameover_y < 0x10) {
                    g->main_state = ST_GAMEOVER_WAIT;
                    return;
                }
            } else {
                return; /* still waiting for the frame handler */
            }
        }
        uint8_t y = g->gameover_y;
        if ((y & 7) != 7) {
            g->board[y] = 7;
            g->anim_counter = 0;
            g->go_wait = 1;
            return;
        }
        sfx_event(g, SND_GAMEOVER);
        g->gameover_y--;
        if (g->gameover_y < 0x10) {
            g->main_state = ST_GAMEOVER_WAIT;
            return;
        }
    }
}

/* ------------------------------------------------------------------ lock / clear chain */

/* Runs the lock-and-match chain; suspends while the clear animation waits for frames. */
static void chain_step(Game *g)
{
    for (;;) {
        if (g->e9e9_phase == 0) {
            if (!g->chain_started) {
                /* E6C4: multiplier = base value, chain flag cleared */
                for (int i = 0; i < 8; i++) g->digits[DIG_MULT + i] = g->digits[DIG_BASE + i];
                g->chain_cleared = 0;
                g->chain_started = 1;
            }
            /* E6D1: rainbow pieces clear the color stacked below them (plus all rainbow cells) */
            int direct = 0;
            if (g->top == 7) {
                g->top++; /* $5C = 8 */
                uint8_t x = eb39(g);
                uint8_t below = g->board[x + 0x18];
                if (below != 0) {
                    uint8_t v = below;
                    for (int i = 0; i < 128; i++) {
                        g->mask[i] = (g->board[i] == v || g->board[i] == 7) ? v : 0;
                    }
                    direct = 1;
                }
            }
            if (!direct) e95a(g); /* falls through into the clear routine (E9E9) */
            /* E9E9: accumulator = height bonus (clamped 12 - row, 0..9) */
            memset(&g->digits[DIG_ACC], 0, 8);
            g->last_mask_val = 0;
            {
                int v = 12 - (int)g->piece_row;
                if (v < 0) v = 0;
                if (v > 9) v = 9;
                g->digits[DIG_ACC] = (uint8_t)v;
            }
            eab5(g);
            {
                int first_scan = g->chain_first;
                g->chain_first = 0;
                if (g->last_mask_val == 0 && first_scan) {
                    /* the first scan of a fresh lock costs enough time that the cleanup
                     * and next spawn happen on the following frame (as in the original) */
                    g->e9e9_phase = 2;
                    return;
                }
            }
            if (g->last_mask_val == 0) {
                g->e9e9_phase = 2; /* nothing marked: straight to the post step */
            } else {
                g->clear_passes++;
                e9e9_scoring(g);
                e946(g, 0x24, 0x3D); /* popup shows the top five digits of the accumulator */
                g->work_1a = 0x11;
                g->popup_offset = 0;
                g->sprites[0x3C] = 0x21;
                g->sprites[0x40] = 0x21;
                g->sprites[0x44] = 0x21;
                g->sprites[0x48] = 0x21;
                g->sprites[0x4C] = 0x21;
                g->e9e9_phase = 1;
                g->anim_wait = 0;
            }
        }
        if (g->e9e9_phase == 1) {
            if (!g->anim_wait) {
                /* EA59: apply the next blink/cycle step, restart the animation counter */
                eab5(g);
                g->anim_counter = 3;
                g->anim_wait = 1;
                anim_update_popup(g);
                return; /* wait for the frame handler to raise the counter to 8 */
            }
            anim_update_popup(g);
            if ((g->anim_counter & 7) != 0) return; /* keep polling next frame */
            /* wait satisfied: two-pulse jingle on even counts >= 6 */
            if (g->work_1a >= 5 && (g->work_1a & 1) == 0) sfx_event(g, SND_CLEAR);
            g->work_1a--;
            if (g->work_1a != 0) {
                g->anim_wait = 0;
                continue; /* the next iteration starts in the same frame */
            }
            /* EAA3: score += accumulator; refresh score and jewel counter */
            e92d(g, DIG_SCORE, DIG_ACC);
            e946(g, 0x0E, 0x01);
            e946(g, 0x14, 0x1D);
            g->e9e9_phase = 2;
            return; /* the chain cleanup continues on the next frame (matches original pacing) */
        }
        /* post-clear step: gravity (drops the still marked cells), multiplier doubles */
        eaf1(g);
        e92d(g, DIG_MULT, DIG_MULT);
        g->chain_cleared |= g->last_mask_val;
        if (g->last_mask_val != 0) {
            g->e9e9_phase = 0;
            continue; /* another pass follows if cells were marked again */
        }
        /* chain bonus: base value tens digit +1 on a chain, -2 without a clear */
        if (g->chain_cleared != 0) {
            if (g->digits[DIG_BASE + 1] < 9) g->digits[DIG_BASE + 1]++;
        } else {
            if (g->digits[DIG_BASE + 1] >= 2) g->digits[DIG_BASE + 1] -= 2;
            else g->digits[DIG_BASE + 1] = 0;
        }
        if (g->top == 8) {
            g->rainbow_flag = 1;
            e946(g, 0x1A, 0x31);
        }
        /* E74E: 70 cleared jewels raise the level and give a rainbow piece */
        if (g->seventy >= 70) {
            g->seventy -= 70;
            e92d(g, DIG_LEVEL, DIG_SCRATCH);
            g->top = 7;
            g->mid = 7;
            g->bot = 7;
            /* the data check loop is long: it holds the main loop for 15 frames */
            g->main_state = ST_LEVEL_BUSY;
            g->level_wait = 15;
            return;
        }
        /* E7B6: jewels reaching the two top rows end the game */
        {
            uint8_t any = 0;
            for (int i = 0; i < 16; i++) any |= g->board[i];
            if (any != 0) {
                g->chain_started = 0;
                g->e9e9_phase = 0;
                g->main_state = ST_GAMEOVER_FILL;
                g->gameover_y = 0x76;
                g->go_wait = 0;
                go_fill_step(g);
                return;
            }
        }
        /* E57C: promote the preview to the current piece, draw a new preview, spawn */
        g->top = g->preview[0];
        g->mid = g->preview[1];
        g->bot = g->preview[2];
        e90d(g);
        g->chain_started = 0;
        g->e9e9_phase = 0;
        spawn_piece(g);
        g->main_state = ST_PLAY;
        play_loop(g);
        return;
    }
}

static void lock_start(Game *g)
{
    g->lock_total++;
    g->chain_started = 0;
    g->chain_first = 1;
    g->e9e9_phase = 0;
    g->anim_wait = 0;
    g->main_state = ST_CHAIN;
    chain_step(g);
}

/* ------------------------------------------------------------------ piece control (E5A6) */

static void play_loop(Game *g)
{
    for (;;) {
        if (g->pause != 0) return; /* paused: wait for the pause flag to clear */
        uint8_t x = eb39(g);
        g->can_left = 1;
        g->can_right = 1;
        g->can_fall = 1;
        if (g->piece_col == 0) g->can_left = 0;
        if (g->board[x - 1] != 0) g->can_left = 0;
        if (g->board[x + 7] != 0) g->can_left = 0;
        if (g->board[x + 15] != 0) g->can_left = 0;
        if (g->piece_col >= 5) g->can_right = 0;
        if (g->board[x + 1] != 0) g->can_right = 0;
        if (g->board[x + 9] != 0) g->can_right = 0;
        if (g->board[x + 17] != 0) g->can_right = 0;
        if (g->piece_row >= 12) g->can_fall = 0;
        if (g->board[x + 24] != 0) g->can_fall = 0;
        /* rotate: with select held (latch $35) only top and bottom are swapped,
         * otherwise (top, mid, bot) <- (bot, top, mid) */
        if (g->pressed & 0xC0) {
            g->pressed = 0;
            uint8_t t = g->top;
            if (g->btn_latch[2] == 0) {
                g->top = g->bot;
                g->bot = g->mid;
                g->mid = t;
            } else {
                g->top = g->bot;
                g->bot = t;
            }
            sfx_event(g, SND_ROTATE);
            eb43(g);
        }
        /* move right */
        if (g->pressed & 0x01) {
            g->pressed = 0;
            if (g->can_right != 0) {
                eb56(g);
                g->piece_col++;
                eb43(g);
                continue;
            }
        }
        /* move left */
        if (g->pressed & 0x02) {
            g->pressed = 0;
            if (g->can_left != 0) {
                eb56(g);
                g->piece_col--;
                eb43(g);
                continue;
            }
        }
        if (g->pressed & 0x04) g->down_held = 0x04; /* $65 keeps the masked bit value 4 */
        g->fall_reload = g->speed;
        /* soft drop: down was pressed at least once and is still held (latch $38) */
        if (g->down_held != 0 && g->btn_latch[5] != 0) g->fall_reload = 2;
        if (g->can_fall == 0) {
            if (x != g->land_row) {
                g->land_row = x;
                sfx_event(g, SND_LAND);
            }
        }
        /* rainbow piece blinks on the board every eighth frame */
        if (g->top == 7 && (g->frame & 7) == 0) {
            if ((g->frame & 8) == 0) eb43(g);
            else eb56(g);
        }
        if (g->fall_timer >= g->fall_reload) {
            g->fall_timer = 0;
            if (g->can_fall == 0) {
                if (g->top == 7) eb43(g); /* make sure the rainbow piece is visible */
                lock_start(g);
                return;
            }
            eb56(g);
            g->piece_row++;
            eb43(g);
            continue; /* the original jumps back to the loop head: flags and landing sound are re-checked at once */
        }
        return; /* nothing to do until the next frame */
    }
}

/* ------------------------------------------------------------------ title / build */

/* E37A..E3AD: draw one color/tile column of the title pattern into the board. */
static void build_title_pattern(Game *g)
{
    uint8_t x = (uint8_t)((uint8_t)(TITLE_TEXT_MID[g->work_1b] - 8) << 4);
    int y = 0x19;
    for (int row = 0; row < 7; row++) {
        uint8_t b = g->title_tiles[x];
        for (int bit = 0; bit < 7; bit++) {
            uint8_t c = (uint8_t)((b >> (7 - bit)) & 1);
            g->board[y++] = c ? g->work_1a : 0;
        }
        x++;
        y++; /* skip column 0 */
    }
}

static void boot_title(Game *g, const uint8_t hi[8]);

/* E3D0..E549: static game screen build (the CPU-bound part runs during the busy ticks). */
static void begin_build(Game *g)
{
    g->ppu_ctrl = 0x03;
    g->nmi_on = 0;
    g->scroll_x = 0xFB;
    e246(g);
    memcpy(g->sprites, SPRITE_TABLE, 256);
    e267(g);
    ef_fill(g, 0x00, 0x2000, 0x00, 0x10); /* clear the whole map */
    /* 16 border strips: 5 tiles reversed at the pair address, 7 tiles reversed 30 bytes below */
    for (int i = 0; i < 16; i++) {
        uint8_t lo = BOARD_ADDR_PAIRS[2 * i];
        uint8_t hi = BOARD_ADDR_PAIRS[2 * i + 1];
        ppu_set_addr(g, (uint16_t)(((uint16_t)hi << 8) | lo));
        for (int x = 4; x >= 0; x--) ppu_data_write(g, BORDER_TOP[x]);
        ppu_set_addr(g, (uint16_t)(((uint16_t)hi << 8) | (uint8_t)(lo + 0x1E)));
        for (int x = 6; x >= 0; x--) ppu_data_write(g, BORDER_MID[x]);
    }
    map_put(g, 0x2057, TITLE_TEXT_TOP, 5);
    map_put(g, 0x20B6, TITLE_TEXT_MID, 7);
    map_put(g, 0x2117, TITLE_TEXT_BOT, 5);
    map_put(g, 0x23C5, ATTR_MAP, 52);
    /* run-length panel */
    {
        uint8_t hi = 0x21, lo = 0x53, y = 0x0F;
        for (int x = 0; x < 27; x++) {
            uint8_t c = TITLE_RLE_CTRL[x];
            if ((c & 0x08) == 0) {
                ppu_set_addr(g, (uint16_t)(((uint16_t)hi << 8) | lo));
                lo = (uint8_t)(lo + 0x20);
                if (lo < 0x20) hi++;
            }
            uint8_t v = (uint8_t)(c & 7);
            if (v == 7) v = 0xFF;
            y = (uint8_t)(y + v);
            if ((c & 0xF0) == 0) {
                ppu_data_write(g, 0x00);
            } else {
                int count = c >> 4;
                do {
                    ppu_data_write(g, y);
                    y++;
                } while (--count);
            }
        }
    }
    /* skyline: 11 rows x 3 pairs, each pair becomes two tiles */
    {
        uint8_t hi = 0x22, lo = 0x40;
        int sx = 0;
        for (int row = 0; row < 11; row++) {
            ppu_set_addr(g, (uint16_t)(((uint16_t)hi << 8) | lo));
            lo = (uint8_t)(lo + 0x20);
            if (lo < 0x20) hi++;
            for (int k = 0; k < 3; k++) {
                uint8_t b = SKYLINE_DATA[sx++];
                ppu_data_write(g, b);
                ppu_data_write(g, b ? (uint8_t)(b + 1) : 0);
            }
        }
    }
    /* single-tile patches */
    for (int i = 0; i < 18; i += 3) {
        ppu_set_addr(g, (uint16_t)(((uint16_t)BOARD_TRIPLES[i] << 8) | BOARD_TRIPLES[i + 1]));
        ppu_data_write(g, BOARD_TRIPLES[i + 2]);
    }
    ef_fill(g, 0x02, 0x2026, 0x0C, 0x00);
    ef_fill(g, 0x02, 0x2386, 0x0C, 0x00);
    /* tile-map checksum over the whole 4 KB window: low $14, high $11 expected */
    ppu_set_addr(g, 0x0000);
    (void)ppu_data_read(g);
    uint16_t sum = 0;
    for (int i = 0; i < 0x1000; i++) sum = (uint16_t)(sum + ppu_data_read(g));
    if (sum != 0x1114) {
        g->main_state = ST_HALT;
        return;
    }
    g->build_wait = 6;
    g->main_state = ST_BUILD_BUSY;
}

/* E54A..E5A4: finish the build (side columns, speed/track init, preview, first piece). */
static void finish_build(Game *g)
{
    g->ppu_ctrl = 0x07; /* +32 increment for the two vertical border fills */
    ef_fill(g, 0x04, 0x2045, 0x1A, 0x00);
    ef_fill(g, 0x04, 0x2052, 0x1A, 0x00);
    g->rainbow_level = 0;
    g->music_track = 0;
    g->music_countdown = 1; /* F04F(0): sequence starts on the first enabled frame */
    g->ppu_ctrl = 0x83;
    g->nmi_on = 1;
    g->speed = 0x3F;
    g->digits[DIG_BASE + 2] = 1; /* base value hundreds digit: 100 */
    g->digits[DIG_SCRATCH] = 1;  /* scratch digit used for "+1" additions */
    e90d(g);
    g->top = g->preview[0];
    g->mid = g->preview[1];
    g->bot = g->preview[2];
    e90d(g);
    spawn_piece(g);
    g->main_state = ST_PLAY;
    play_loop(g);
}

/* E283..E3AF: build the title / attract screen. */
static void boot_title(Game *g, const uint8_t hi[8])
{
    memset(g, 0, sizeof(*g));
    g->music_req = -1;
    memcpy(g->hiscore, hi, 8);
    g->rng_lo = 0xAC;
    g->rng_hi = 0xAC;
    e246(g);
    g->ppu_ctrl = 0x03;
    g->ppu_mask = 0x06;
    g->scroll_x = 0xED;
    g->scroll_y = 0x00;
    ef_fill(g, 0x00, 0x2000, 0x00, 0x10);
    ppu_set_addr(g, 0x3F00);
    for (int i = 0; i < 32; i++) ppu_data_write(g, PALETTE_MAIN[i]);
    map_put(g, 0x2289, TITLE_TEXT_HI, 9);
    map_put(g, 0x22C7, TITLE_TEXT_AUTHOR, 13);
    map_put(g, 0x2325, TITLE_TEXT_SCORE, 8);
    ppu_set_addr(g, 0x23E8);
    for (int i = 0; i < 24; i++) ppu_data_write(g, 0xAF);
    ppu_set_addr(g, 0x232E);
    for (int x = 6; x >= 0; x--) ppu_data_write(g, (uint8_t)(g->hiscore[x] | 0xD0));
    g->title_flag = (uint8_t)(g->ppu_ctrl | 0x80);
    g->nmi_on = 1;
    g->work_1b = 0;
    g->work_1a = 1;
    build_title_pattern(g);
    g->frame = 0;
    g->main_state = ST_TITLE_WAIT;
}

/* Reset to the title while keeping the better score (used by the game-over reset path). */
static void reset_to_title(Game *g)
{
    uint8_t kept[8];
    memcpy(kept, g->hiscore, 8);
    for (int x = 7; x >= 0; x--) {
        if (g->hiscore[x] != g->digits[DIG_SCORE + x]) {
            if (g->hiscore[x] < g->digits[DIG_SCORE + x]) {
                for (int i = 0; i < 8; i++) kept[i] = g->digits[DIG_SCORE + i];
            }
            break;
        }
    }
    boot_title(g, kept);
}

/* ------------------------------------------------------------------ game-over text loop */

static void go_wait_loop(Game *g)
{
    /* every 32 frames rewrite the caption (blinking on bit 5) */
    if ((g->frame & 0x1F) == 0) {
        for (int x = 0; x < 10; x++) {
            uint8_t y = (g->frame & 0x20) ? GAMEOVER_TEXT[x] : 0;
            g->q_data[x] = y;
            g->q_hi[x] = 0x20;
            g->q_lo[x] = (uint8_t)(0xE7 + x);
        }
        g->q_count = 10;
    }
    /* the original leaves this loop only when the start latch is set on this frame */
    if (g->btn_latch[3] != 0) {
        g->ppu_ctrl = 0x03;
        g->nmi_on = 0;
        if (g->held != 0x31) {
            reset_to_title(g);
            return;
        }
        /* select + start + right: show the saved sprite set, wait for start, then continue */
        memcpy(g->save_sprites, g->sprites, 256);
        memset(g->sprites, 0, 256);
        memcpy(g->sprites, &DATA_E000[0x871], 0x30);
        memset(g->prev_board, 0, 128);
        memset(g->board, 0, 128);
        e267(g);
        g->title_flag++; /* becomes 1 */
        g->ppu_ctrl = 0x0A;
        g->nmi_on = 1;
        g->main_state = ST_CONTINUE_WAIT;
    }
}

static void continue_run(Game *g)
{
    g->title_flag = 0;
    g->pause = 0;
    g->ppu_ctrl = 0x03;
    g->nmi_on = 1;
    memcpy(g->sprites, g->save_sprites, 256);
    g->top = g->preview[0];
    g->mid = g->preview[1];
    g->bot = g->preview[2];
    e90d(g);
    g->chain_started = 0;
    g->e9e9_phase = 0;
    spawn_piece(g);
    g->main_state = ST_PLAY;
    play_loop(g);
}

/* ------------------------------------------------------------------ frame handler */

static uint8_t read_cloud_byte(const Game *g)
{
    uint16_t a = (uint16_t)(((uint16_t)g->ptr_hi << 8) | g->ptr_lo);
    if (a >= 0xE000) return DATA_E000[a - 0xE000];
    if (a == 0) return g->scratch0; /* very first read comes from zero page address 0 */
    return 0;
}

static void run_nmi(Game *g, const GameInput *in)
{
    /* live color 3: rainbow level color, or black while a clear is in progress */
    uint8_t col = PALETTE_RAINBOW[((g->rainbow_level & 7) << 2) + 3];
    if (g->last_mask_val != 0) col = 0x30;
    g->palette[3] = col;
    /* flush pending map writes */
    if (g->q_count != 0) {
        for (int i = 0; i < g->q_count; i++) {
            vram_write(g, (uint16_t)(((uint16_t)g->q_hi[i] << 8) | g->q_lo[i]), g->q_data[i]);
        }
        g->q_count = 0;
    }
    /* pad scan: A, B, Select, Start, Up, Down, Left, Right -> masks $80 .. $01 */
    uint8_t mask = 0x80;
    g->pressed = 0;
    g->held = 0;
    for (int x = 0; x < 8; x++) {
        bool down = false;
        switch (x) {
        case 0: down = in->a; break;
        case 1: down = in->b; break;
        case 2: down = in->select; break;
        case 3: down = in->start; break;
        case 4: down = in->up; break;
        case 5: down = in->down; break;
        case 6: down = in->left; break;
        default: down = in->right; break;
        }
        if (down) {
            g->held |= mask;
            if (g->btn_latch[x] == 0) {
                g->pressed |= mask;
                g->btn_latch[x] = g->pressed; /* the original stores the accumulated press mask */
            }
        } else {
            g->btn_latch[x] = 0;
        }
        mask = (uint8_t)(mask >> 1);
    }
    if (g->pressed & 0x10) g->pause ^= 0xFF;
    /* direction repeat: counters at $3E/$3D, enabled by the latch of the matching
     * direction (X=1: right latch $3A + repeat bit $01; X=0: left latch $39 + bit $02);
     * an automatic repeat press fires every 8 held frames */
    {
        uint8_t m = 0x01;
        for (int x = 1; x >= 0; x--) {
            if (g->btn_latch[x + 6] == 0) g->das[x] = 0;
            g->das[x]++;
            if (g->das[x] >= 8) {
                g->das[x] = 0;
                g->pressed |= m;
            }
            m = (uint8_t)(m << 1);
        }
    }
    /* rainbow level: next speed, next track, palette upload */
    if (g->rainbow_flag) {
        g->rainbow_level++;
        uint8_t lvl = g->rainbow_level;
        uint8_t sp = SPEED_TABLE[lvl & 31];
        if (lvl >= 0x20) sp = 0x0B;
        if (lvl >= 0x30) sp = 0x08;
        g->speed = sp;
        g->music_track = (uint8_t)(lvl & 0x0F);
        g->music_countdown = 0x10; /* F04F(track) followed by the 16 frame lead-in */
        g->rainbow_flag = 0;
        for (int i = 0; i < 4; i++) {
            g->q_data[i] = PALETTE_RAINBOW[((lvl & 7) << 2) + i];
            g->q_hi[i] = 0x3F;
            g->q_lo[i] = (uint8_t)i;
        }
        g->q_count = 4;
    }
    /* preview strip: three cells below the board preview */
    if (g->preview_flag) {
        g->preview_flag = 0;
        uint8_t lo = 0x42, hi = 0x20;
        for (int x = 0; x < 3; x++) {
            queue_cell(g, g->preview[x], (uint16_t)(((uint16_t)hi << 8) | lo));
            lo = (uint8_t)(lo + 0x40);
        }
    }
    /* board differences -> map write queue (board rows 1..14, columns 1..7) */
    {
        int x = 9;
        uint8_t hi = 0x20, lo = 0x06;
        for (int row = 0; row < 0x0E; row++) {
            for (int col = 0; col < 7; col++, x++) {
                uint8_t val = g->board[x];
                if (val != g->prev_board[x] && g->q_count < 0x1C) {
                    g->prev_board[x] = val;
                    if (x < 0x10 && val == 0) {
                        uint8_t y = g->q_count;
                        g->q_data[y] = 0;
                        g->q_data[y + 1] = 0;
                        g->q_data[y + 2] = 2;
                        g->q_data[y + 3] = 2;
                        ee1f(g, y, lo, hi);
                        ee3c(g, y, val, lo, hi);
                    } else {
                        queue_cell(g, val, (uint16_t)(((uint16_t)hi << 8) | lo));
                    }
                }
                lo = (uint8_t)(lo + 2);
            }
            x++; /* skip the left sentinel column */
            lo = (uint8_t)(lo + 0x32);
            if (lo < 0x32) hi++;
        }
    }
    /* saturating fall timer, animation counter, popup offset */
    if (g->fall_timer != 0xFF) g->fall_timer++;
    g->anim_counter++;
    g->popup_offset = (uint8_t)(g->popup_offset + 2);
    if (g->title_flag == 0) {
        /* statue tiles alternate every 23 frames */
        g->statue_t++;
        if (g->statue_t >= 0x17) {
            g->statue_t = 0;
            uint8_t x = 0x9B;
            if (x == g->sprites[0x51]) x = 0xBD;
            g->sprites[0x51] = x;
            g->sprites[0x55] = (uint8_t)(x + 1);
            g->sprites[0x59] = (uint8_t)(x + 2);
            g->sprites[0x5D] = (uint8_t)(x + 3);
        }
        /* walking figure moves up every 3 frames and repeats after 0xFC */
        g->walker_t++;
        if (g->walker_t >= 3) {
            g->walker_t = 0;
            g->sprites[0x7C]--;
            g->sprites[0x80]--;
            g->sprites[0x88]--;
            g->sprites[0x8C]--;
            if (g->sprites[0x8C] == 0xFC) {
                memcpy(&g->sprites[0x7C], &SPRITE_TABLE[0x7C], 0x14);
            }
        }
        /* clouds: each has its own period, drifts up and picks a tile from the data stream */
        for (int x = 0; x < 10; x++) {
            g->cloud_timer[x]++;
            if (g->cloud_timer[x] >= CLOUD_PERIOD[x]) {
                g->cloud_timer[x] = 0;
                int z = x * 4;
                g->sprites[0xD8 + z]--;
                if (g->sprites[0xD8 + z] == 0) g->sprites[0xD8 + z] = 0xBF;
                uint8_t a = read_cloud_byte(g);
                g->sprites[0xD9 + z] = (a >= 0x20) ? 0xDA : 0;
                g->ptr_lo++;
                uint8_t carry = (g->ptr_lo == 0) ? 1 : 0;
                g->ptr_hi = (uint8_t)((uint8_t)(g->ptr_hi + carry) & 0x1F);
                g->ptr_hi = (uint8_t)(g->ptr_hi | 0xE0);
            }
        }
        /* sequencer tick: paused frames do not advance it; only the track start is
         * scheduled here because the music itself is played from pre-rendered audio */
        if (g->pause == 0 && g->music_countdown > 0) {
            g->music_countdown--;
            if (g->music_countdown == 0) {
                g->music_req = (int8_t)g->music_track;
                g->music_total++;
            }
        }
    }
    g->frame++;
}

/* ------------------------------------------------------------------ main loop */

static void main_step(Game *g)
{
    switch (g->main_state) {
    case ST_TITLE_WAIT:
        if (g->pause != 0) { /* E3B7: start pressed */
            begin_build(g);
            return;
        }
        if (g->frame < 0x1D) return; /* wait 29 frames per step */
        g->work_1a++;
        if (g->work_1a >= 7) {
            g->work_1b++;
            if (g->work_1b >= 7) { /* attract finished: start playing automatically */
                begin_build(g);
                return;
            }
            g->work_1a = 1;
        }
        build_title_pattern(g);
        g->frame = 0;
        return;
    case ST_BUILD_BUSY:
        g->build_wait--;
        if (g->build_wait == 0) finish_build(g);
        return;
    case ST_PLAY:
        play_loop(g);
        return;
    case ST_CHAIN:
        chain_step(g);
        return;
    case ST_GAMEOVER_FILL:
        go_fill_step(g);
        return;
    case ST_GAMEOVER_WAIT:
        go_wait_loop(g);
        return;
    case ST_CONTINUE_WAIT:
        if (g->pause == 0) return;
        continue_run(g);
        return;
    case ST_LEVEL_BUSY:
        g->level_wait--;
        if (g->level_wait == 0) {
            if (level_checksum_ok()) {
                g->chain_started = 0;
                g->e9e9_phase = 0;
                spawn_piece(g);
                g->main_state = ST_PLAY;
                play_loop(g);
            } else {
                g->main_state = ST_HALT;
            }
        }
        return;
    default:
        return;
    }
}

void game_init(Game *g)
{
    static const uint8_t zeros[8] = { 0 };
    boot_title(g, zeros);
}

void game_tick(Game *g, const GameInput *in)
{
    g->frame_total++;
    if (g->nmi_on) run_nmi(g, in);
    main_step(g);
}

int game_take_sfx(Game *g)
{
    int m = g->sfx_events;
    g->sfx_events = 0;
    return m;
}

int game_take_music(Game *g)
{
    int t = g->music_req;
    g->music_req = -1;
    return t;
}

bool game_paused(const Game *g)
{
    return g->pause != 0;
}
