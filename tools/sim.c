/*
 * sim.c -- headless regression tests and fuzz checks for Magic Jewelry (no SDL).
 *
 * Build:  powershell -NoProfile -ExecutionPolicy Bypass -File build-tool.ps1 -ProjDir . -Sources "tools\sim.c,src\game.c"
 * Run:    .\build\sim.exe
 *
 * Part 1 replays the exact input plans that were recorded with FCEUX (the behavioral
 * oracle) and compares selected checkpoints with the captured values in sim_refs.h:
 * title/attract frames, game start, piece control (moves, rotate, select-swap, soft
 * drop, pause, DAS), a lock with a three-in-a-row clear and chain bonus, level-up to
 * the rainbow piece (70-jewel counter), rainbow clear with track switch and the
 * game-over fill / blinking caption.
 * Part 2 checks timing, scoring and state invariants directly, then fuzzes random
 * input streams.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "game.h"
#include "assets.h"
#include "sim_refs.h"

static int g_pass, g_fail;

#define CHECK(cond, name) do { \
    if (cond) { g_pass++; } \
    else { g_fail++; printf("FAIL %s (%s:%d)\n", name, __FILE__, __LINE__); } \
} while (0)

/* FCEUX probe hex-mask -> game input (bits: 80 R, 40 L, 20 D, 10 U, 08 Start, 04 Select, 02 B, 01 A). */
static GameInput pad_mask(uint8_t m)
{
    GameInput in;
    in.a = (m & 0x01) != 0;
    in.b = (m & 0x02) != 0;
    in.select = (m & 0x04) != 0;
    in.start = (m & 0x08) != 0;
    in.up = (m & 0x10) != 0;
    in.down = (m & 0x20) != 0;
    in.left = (m & 0x40) != 0;
    in.right = (m & 0x80) != 0;
    return in;
}

static GameInput pad_none(void) { GameInput in; memset(&in, 0, sizeof(in)); return in; }
static GameInput pad_start_only(void) { return pad_mask(0x08); }

/* ------------------------------------------------------------------ reference formatters */

static void fmt_trace1(const Game *g, char *b, size_t n)
{
    snprintf(b, n,
             "46=%02X 3F=%02X 47=%02X 1A=%02X 1B=%02X 59=%02X 56=%02X 57=%02X 58=%02X 5A=%02X 5B=%02X "
             "5C=%02X 5D=%02X 5E=%02X 5F=%02X 60=%02X 61=%02X 55=%02X 44=%02X 45=%02X 69=%02X 6A=%02X "
             "6D=%02X 43=%02X 36=%02X 33=%02X",
             g->title_flag, g->pause, g->frame, g->work_1a, g->work_1b, g->fall_timer, g->piece_col,
             g->piece_row, g->land_row, g->fall_reload, g->speed, g->top, g->mid, g->bot, g->preview[0],
             g->preview[1], g->preview[2], g->q_count, g->rng_lo, g->rng_hi, g->anim_counter,
             g->popup_offset, g->rainbow_level, g->scroll_x, g->btn_latch[3], g->btn_latch[0]);
}

static void fmt_clear(const Game *g, char *b, size_t n)
{
    int p = snprintf(b, n,
                     "56=%02X 57=%02X 59=%02X 5A=%02X 5C=%02X 5D=%02X 5E=%02X 66=%02X 67=%02X 68=%02X "
                     "69=%02X 6A=%02X 6E=%02X A0=%02X | ",
                     g->piece_col, g->piece_row, g->fall_timer, g->fall_reload, g->top, g->mid, g->bot,
                     g->last_mask_val, g->chain_cleared, g->match_count, g->anim_counter, g->popup_offset,
                     g->seventy, g->digits[DIG_BASE + 1]);
    for (int r = 12; r <= 14; r++) {
        for (int c = 0; c < 8; c++) p += snprintf(b + p, n - (size_t)p, "%s%02X", c ? " " : "", g->board[r * 8 + c]);
        if (r < 14) p += snprintf(b + p, n - (size_t)p, " | ");
    }
    p += snprintf(b + p, n - (size_t)p, " | ");
    for (int i = 0; i < 56; i++) p += snprintf(b + p, n - (size_t)p, "%d", g->digits[i]);
}

static void fmt_play(const Game *g, char *b, size_t n)
{
    int p = snprintf(b, n,
                     "56=%02X 57=%02X 58=%02X 59=%02X 5A=%02X 5C=%02X 5D=%02X 5E=%02X 5F=%02X 60=%02X "
                     "61=%02X 3F=%02X 47=%02X 65=%02X 3B=%02X 3C=%02X 66=%02X 67=%02X 68=%02X 69=%02X | ",
                     g->piece_col, g->piece_row, g->land_row, g->fall_timer, g->fall_reload, g->top, g->mid,
                     g->bot, g->preview[0], g->preview[1], g->preview[2], g->pause, g->frame, g->down_held,
                     g->pressed, g->held, g->last_mask_val, g->chain_cleared, g->match_count, g->anim_counter);
    for (int r = 1; r <= 14; r++)
        for (int c = 1; c <= 6; c++) p += snprintf(b + p, n - (size_t)p, "%X", g->board[r * 8 + c] & 0x0F);
    p += snprintf(b + p, n - (size_t)p, " | ");
    for (int k = 0; k < 8; k++) p += snprintf(b + p, n - (size_t)p, "%d", g->digits[DIG_SCORE + k]);
}

static void fmt_level(const Game *g, char *b, size_t n)
{
    snprintf(b, n,
             "%02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X",
             g->seventy, g->top, g->mid, g->bot, g->preview[0], g->preview[1], g->preview[2],
             g->rainbow_flag, g->rainbow_level, g->speed, g->piece_row, g->fall_timer, g->anim_counter,
             g->digits[DIG_LEVEL], g->digits[DIG_LEVEL + 1], g->digits[DIG_ACC], g->digits[DIG_ACC + 1],
             g->digits[DIG_ACC + 2], g->digits[DIG_ACC + 3], g->digits[DIG_ACC + 4], g->digits[DIG_SCRATCH],
             g->palette[3]);
}

static void fmt_go(const Game *g, char *b, size_t n)
{
    int p = snprintf(b, n, "57=%02X 59=%02X 69=%02X 6A=%02X 47=%02X 55=%02X 66=%02X | ",
                     g->piece_row, g->fall_timer, g->anim_counter, g->popup_offset, g->frame, g->q_count,
                     g->last_mask_val);
    for (int a = 0; a < 24; a++) p += snprintf(b + p, n - (size_t)p, "%02X", g->board[a]);
    p += snprintf(b + p, n - (size_t)p, " | ");
    for (int r = 6; r <= 9; r++)
        for (int c = 6; c <= 17; c++) p += snprintf(b + p, n - (size_t)p, "%02X", g->map[r * 32 + c]);
}

static void check_refs(const RefCheck *refs, int count, int frame, const char *got, const char *tag)
{
    for (int i = 0; i < count; i++) {
        if (refs[i].frame != frame) continue;
        if (strcmp(refs[i].s, got) == 0) {
            g_pass++;
        } else {
            g_fail++;
            printf("FAIL %s frame %d\n  ref: %s\n  got: %s\n", tag, frame, refs[i].s, got);
        }
    }
}

#define COUNT_OF(a) ((int)(sizeof(a) / sizeof((a)[0])))

/* ------------------------------------------------------------------ reference runs */

static void ref_trace1(void)
{
    Game g;
    game_init(&g);
    int n = COUNT_OF(REF_TRACE1);
    for (int t = 1; t <= 143; t++) {
        GameInput in = pad_none();
        if (t >= 53 && t <= 55) in.start = true;
        game_tick(&g, &in);
        char got[400];
        fmt_trace1(&g, got, sizeof(got));
        check_refs(REF_TRACE1, n, t + 7, got, "trace1");
    }
}

static void ref_clear(void)
{
    Game g;
    game_init(&g);
    int n = COUNT_OF(REF_CLEAR);
    int ev_music = -1, ev_land = -1, ev_jingles = 0;
    int jingle_frames[8];
    for (int t = 1; t <= 1143; t++) {
        GameInput in = pad_none();
        if (t >= 54 && t <= 56) in.start = true;
        game_tick(&g, &in);
        int fc = t + 7;
        int sfx = game_take_sfx(&g);
        if (sfx & (1 << SND_LAND)) ev_land = fc;
        if (sfx & (1 << SND_CLEAR)) {
            if (ev_jingles < 8) jingle_frames[ev_jingles] = fc;
            ev_jingles++;
        }
        int mu = game_take_music(&g);
        if (mu >= 0 && ev_music < 0) ev_music = fc;
        if (t == 63) { /* forced row: three cells of color 1 at row 12 */
            g.board[12 * 8 + 1] = 1;
            g.board[12 * 8 + 2] = 1;
            g.board[12 * 8 + 3] = 1;
        }
        if (fc >= 70) {
            char got[600];
            fmt_clear(&g, got, sizeof(got));
            check_refs(REF_CLEAR, n, fc, got, "clear-probe");
        }
    }
    CHECK(ev_music == 68, "clear-probe music starts at frame 68 (FCEUX first writes 67)");
    CHECK(ev_land == 823, "clear-probe landing sound at frame 823 (FCEUX noise write 822)");
    CHECK(ev_jingles == 6, "clear-probe six two-pulse jingles");
    CHECK(jingle_frames[0] == 896 && jingle_frames[5] == 946, "clear-probe jingle spacing 10 frames");
}

static uint8_t play_plan_mask(const uint8_t *plan, int frame)
{
    return (frame >= 0 && frame < 480) ? plan[frame] : 0;
}

static void ref_play(void)
{
    static uint8_t plan[480];
    static const int rg[][3] = {
        {60, 65, 0x08}, {130, 137, 0x80}, {150, 159, 0x40}, {170, 170, 0x01},
        {180, 181, 0x04}, {182, 183, 0x05}, {190, 191, 0x02}, {200, 201, 0x01},
        {205, 206, 0x02}, {210, 229, 0x20}, {240, 241, 0x08}, {255, 256, 0x08},
        {270, 271, 0x01}
    };
    memset(plan, 0, sizeof(plan));
    for (unsigned k = 0; k < sizeof(rg) / sizeof(rg[0]); k++)
        for (int f = rg[k][0]; f <= rg[k][1]; f++) plan[f] = (uint8_t)rg[k][2];
    Game g;
    game_init(&g);
    int n = COUNT_OF(REF_PLAY);
    GameInput last = pad_none();
    for (int t = 1; t <= 470; t++) {
        int fc = t + 6;
        /* probe.lua keeps the mask until the next defined plan line */
        last = pad_mask(play_plan_mask(plan, fc));
        /* emulate the sticky-plan semantics: the table above holds explicit ranges */
        game_tick(&g, &last);
        (void)game_take_sfx(&g);
        (void)game_take_music(&g);
        if (fc >= 110 && fc <= 460) {
            char got[600];
            fmt_play(&g, got, sizeof(got));
            check_refs(REF_PLAY, n, fc, got, "play-probe");
        }
    }
}

static void ref_level(void)
{
    Game g;
    game_init(&g);
    int n = COUNT_OF(REF_LEVEL);
    int ev_music0 = -1, ev_music1 = -1;
    int ev_clear_count = 0, ev_clear_first = -1;
    int ev_land[4], ev_land_n = 0;
    for (int t = 1; t <= 1800; t++) {
        int fc = t + 6;
        GameInput in = pad_none();
        if (t >= 54 && t <= 59) in.start = true;
        if (t == 94) g.seventy = 0x46; /* probe writes the 70-jewel counter at fc=100 */
        game_tick(&g, &in);
        int sfx = game_take_sfx(&g);
        if ((sfx & (1 << SND_LAND)) && ev_land_n < 4) ev_land[ev_land_n++] = fc;
        if (sfx & (1 << SND_CLEAR)) {
            if (ev_clear_first < 0) ev_clear_first = fc;
            ev_clear_count++;
        }
        int mu = game_take_music(&g);
        if (mu == 0 && ev_music0 < 0) ev_music0 = fc;
        if (mu == 1 && ev_music1 < 0) ev_music1 = fc;
        if (fc >= 740 && fc <= 1800) {
            char got[300];
            fmt_level(&g, got, sizeof(got));
            check_refs(REF_LEVEL, n, fc, got, "level-probe");
        }
    }
    CHECK(ev_music0 == 67, "level-probe track 0 starts at frame 67 (FCEUX first writes 67)");
    CHECK(ev_land_n == 2 && ev_land[0] == 822 && ev_land[1] == 1468, "level-probe landing sounds (822, 1468)");
    CHECK(ev_clear_count == 6 && ev_clear_first == 1541, "level-probe rainbow clear gives six jingles from 1541");
    CHECK(ev_music1 == 1633, "level-probe track 1 starts at frame 1633");
    CHECK(g.rainbow_level == 1 && g.speed == 0x34, "level-probe after rainbow: level 1, speed 0x34");
    CHECK(g.digits[DIG_LEVEL] == 1, "level-probe LEVEL digit = 1");
}

static void ref_go(void)
{
    Game g;
    game_init(&g);
    int n = COUNT_OF(REF_GO);
    int ev_over = 0, ev_land = 0;
    for (int t = 1; t <= 1240; t++) {
        int fc = t + 6;
        GameInput in = pad_none();
        if (t >= 54 && t <= 59) in.start = true;
        if (t == 94) g.board[2] = 3; /* forced jewel in the top row -> stack overflow on lock */
        game_tick(&g, &in);
        int sfx = game_take_sfx(&g);
        if (sfx & (1 << SND_GAMEOVER)) ev_over++;
        if (sfx & (1 << SND_LAND)) ev_land++;
        (void)game_take_music(&g);
        if (fc >= 875 && fc <= 1240) {
            char got[700];
            fmt_go(&g, got, sizeof(got));
            check_refs(REF_GO, n, fc, got, "go-probe");
        }
    }
    /* the forced jewel sat in the top row (0), which gravity always clears before the
     * overflow test; the original therefore keeps playing normally (matched 366 frames) */
    CHECK(g.main_state == ST_PLAY, "go-probe: a jewel in the top row is wiped by gravity, play continues");
    CHECK(ev_land == 1 && ev_over == 0, "go-probe: landing sound once, no game-over effects");
    CHECK(g.piece_total == 2 && g.lock_total == 1, "go-probe: second piece spawned, first lock done");
}

/* ------------------------------------------------------------------ direct checks */

static void start_game(Game *g, int start_tick)
{
    game_init(g);
    for (int t = 1; t < start_tick; t++) {
        GameInput in = pad_none();
        game_tick(g, &in);
    }
    for (int k = 0; k < 3; k++) {
        GameInput in = pad_start_only();
        game_tick(g, &in);
    }
    (void)game_take_sfx(g);
    (void)game_take_music(g);
}

static int digit_value(const Game *g, int base, int ndig)
{
    int v = 0;
    for (int i = ndig - 1; i >= 0; i--) v = v * 10 + g->digits[base + i];
    return v;
}

/* Start the game and run to tick 60: the first frame handler after the build has run,
 * so the Start latch is released and the direction repeat counters are primed. */
static void start_ready(Game *g)
{
    start_game(g, 53);
    for (int t = 56; t <= 60; t++) {
        GameInput in = pad_none();
        game_tick(g, &in);
    }
}

/* Synthetic tests move the piece to another row by hand: remove the cells drawn at
 * the spawn position (column 4, rows 0..2) first. */
static void detach_piece_from_spawn(Game *g)
{
    g->board[4] = 0;
    g->board[12] = 0;
    g->board[20] = 0;
}

static void test_boot_title(void)
{
    Game g;
    game_init(&g);
    CHECK(g.main_state == ST_TITLE_WAIT, "boot: title wait state");
    CHECK(g.title_flag == 0x83 && g.scroll_x == 0xED && g.frame == 0, "boot: title video setup");
    CHECK(g.rng_lo == 0xAC && g.rng_hi == 0xAC, "boot: generator seed 0xACAC");
    CHECK(g.piece_total == 0 && g.title_flag == 0x83, "boot: no game piece yet");
    int pal_ok = 1;
    for (int i = 0; i < 32; i++) if (g.palette[i] != PALETTE_MAIN[i]) pal_ok = 0;
    CHECK(pal_ok, "boot: main palette copied");
    int map_ok = 1;
    for (int i = 0; i < 9; i++) if (g.map[0x289 + i] != TITLE_TEXT_HI[i]) map_ok = 0;
    for (int i = 0; i < 13; i++) if (g.map[0x2C7 + i] != TITLE_TEXT_AUTHOR[i]) map_ok = 0;
    for (int i = 0; i < 8; i++) if (g.map[0x325 + i] != TITLE_TEXT_SCORE[i]) map_ok = 0;
    for (int i = 0; i < 24; i++) if (g.map[0x3E8 + i] != 0xAF) map_ok = 0;
    for (int i = 0; i < 7; i++) if (g.map[0x32E + i] != 0xD0) map_ok = 0;
    CHECK(map_ok, "boot: title text, caption and attribute tiles");
    int nz = 0;
    for (int i = 0; i < 128; i++) if (g.board[i] != 0) nz++;
    CHECK(nz == 23, "boot: title pattern has 23 marked cells (color 1, first column)");
    CHECK(g.work_1a == 1 && g.work_1b == 0, "boot: attract starts at color 1, column 0");

    /* 29 frames later the color advances and the board is redrawn */
    for (int t = 0; t < 29; t++) { GameInput in = pad_none(); game_tick(&g, &in); }
    CHECK(g.work_1a == 2 && g.work_1b == 0 && g.frame == 0, "title: color advances every 29 frames");
    int nz2 = 0;
    for (int i = 0; i < 128; i++) if (g.board[i] != 0) nz2++;
    CHECK(nz2 == 23, "title: next color column has 23 cells");

    /* attract mode runs all 6 colors x 7 columns (29 frames each) and starts the game by itself */
    Game a;
    game_init(&a);
    int tick_build = -1, tick_play = -1;
    for (int t = 1; t <= 1300; t++) {
        GameInput in = pad_none();
        game_tick(&a, &in);
        if (tick_build < 0 && a.main_state == ST_BUILD_BUSY) tick_build = t;
        if (tick_play < 0 && a.main_state == ST_PLAY) { tick_play = t; break; }
    }
    CHECK(tick_build == 42 * 29, "attract: build starts after 6 colors x 7 columns x 29 frames");
    CHECK(tick_play == 42 * 29 + 6, "attract: build takes six frames, then the first piece spawns");
    CHECK(a.piece_total == 1 && a.title_flag == 0, "attract: auto-started game has a piece and no title flag");
}

static void test_start_timing(void)
{
    Game g;
    game_init(&g);
    for (int t = 1; t <= 58; t++) {
        GameInput in = pad_none();
        if (t >= 53 && t <= 55) in.start = true;
        game_tick(&g, &in);
        if (t == 53) {
            CHECK(g.main_state == ST_BUILD_BUSY && g.build_wait == 6, "start: build begins on the press frame");
            CHECK(g.title_flag == 0 && g.scroll_x == 0xFB && g.q_count == 0, "start: build clears the title flag and sets scroll");
            CHECK(g.frame == 0x18 && g.piece_total == 0, "start: build pauses the frame counter");
            CHECK(g.btn_latch[3] == 0x10, "start: Start latch stores the pressed mask");
        }
        if (t >= 54 && t <= 58) {
            CHECK(g.main_state == ST_BUILD_BUSY && g.frame == 0x18 && g.piece_total == 0, "start: busy frames hold still");
        }
    }
    { GameInput in = pad_none(); game_tick(&g, &in); } /* tick 59 */
    CHECK(g.main_state == ST_PLAY && g.piece_total == 1, "start: build finishes at tick 59");
    CHECK(g.rng_lo == 0x2E && g.rng_hi == 0x46, "start: generator state 0x2E46 after six draws");
    CHECK(g.preview[0] == 6 && g.preview[1] == 6 && g.preview[2] == 6, "start: preview 6,6,6");
    CHECK(g.top == 5 && g.mid == 1 && g.bot == 3, "start: first piece 5,1,3");
    CHECK(g.piece_col == 3 && g.piece_row == 0 && g.speed == 0x3F && g.fall_reload == 0x3F, "start: piece at column 3, speed 0x3F");
    CHECK(g.board[4] == 5 && g.board[12] == 1 && g.board[20] == 3, "start: piece drawn at rows 0..2 column 4");
    CHECK(digit_value(&g, DIG_BASE, 3) == 100 && g.digits[DIG_SCRATCH] == 1, "start: base value 100, scratch 1");
    { GameInput in = pad_none(); game_tick(&g, &in); } /* tick 60 */
    CHECK(g.fall_timer == 1 && g.q_count == 0x1E, "start: first game frame queues the screen redraw and ticks the fall timer");

    /* normal fall: one row every 63 frames starting from the spawn */
    int row1_tick = -1, land_tick = -1;
    for (int t = 61; t <= 900 && land_tick < 0; t++) {
        GameInput in = pad_none();
        game_tick(&g, &in);
        if (row1_tick < 0 && g.piece_row == 1) row1_tick = t;
        if (g.land_row != 0) land_tick = t;
    }
    CHECK(row1_tick == 122, "falling: first row step at tick 122 (63 frames after the spawn frame)");
    CHECK(land_tick == 815 && g.piece_row == 12 && g.land_row == 12 * 8 + 4, "landing: piece reaches row 12 at tick 815 and plays the landing sound");
    CHECK(g.sfx_total[SND_LAND] == 1, "landing: one landing sound");
}

static void test_piece_controls(void)
{
    Game g;
    start_ready(&g);
    CHECK(g.main_state == ST_PLAY, "controls: game ready");

    /* A rotates (top,mid,bot) <- (bot,top,mid) */
    { GameInput in = pad_mask(0x01); game_tick(&g, &in); }
    CHECK(g.top == 3 && g.mid == 5 && g.bot == 1, "rotate A: (5,1,3) -> (3,5,1)");
    CHECK(g.board[4] == 3 && g.board[12] == 5 && g.board[20] == 1, "rotate A: board cells updated");
    CHECK(g.sfx_total[SND_ROTATE] == 1 && g.pressed == 0, "rotate A: sound and pressed flag consumed");
    { GameInput in = pad_none(); game_tick(&g, &in); }
    /* hold select, then B rotates the other way: swap top and bottom only */
    { GameInput in = pad_mask(0x04); game_tick(&g, &in); }
    { GameInput in = pad_mask(0x06); game_tick(&g, &in); } /* select + B */
    CHECK(g.btn_latch[2] != 0, "select: latch remembers the held select button");
    CHECK(g.top == 1 && g.mid == 5 && g.bot == 3, "select + B: top and bottom swapped only");
    { GameInput in = pad_none(); game_tick(&g, &in); }

    /* right moves one column per press, clamped at column 5 */
    for (int k = 0; k < 3; k++) {
        GameInput p = pad_mask(0x80); game_tick(&g, &p);
        GameInput n = pad_none(); game_tick(&g, &n);
    }
    CHECK(g.piece_col == 5, "move right: three presses from column 3 clamp at column 5");
    CHECK(g.board[6] == 1 && g.board[14] == 5 && g.board[22] == 3, "move right: piece redrawn at the new column");
    CHECK(g.board[4] == 0 && g.board[12] == 0 && g.board[20] == 0, "move right: old cells cleared");
    /* left moves back down to column 0, clamped */
    for (int k = 0; k < 7; k++) {
        GameInput p = pad_mask(0x40); game_tick(&g, &p);
        GameInput n = pad_none(); game_tick(&g, &n);
    }
    CHECK(g.piece_col == 0, "move left: seven presses clamp at column 0");
    CHECK(g.board[1] == 1 && g.board[9] == 5 && g.board[17] == 3, "move left: piece at column 0 (board column 1)");

    /* neighbor blocking: put a jewel to the right of the piece middle */
    Game g2;
    start_ready(&g2);
    g2.board[2 * 8 + 5] = 4; /* row 2, right neighbor of the piece (column 4) */
    { GameInput in = pad_mask(0x80); game_tick(&g2, &in); }
    CHECK(g2.piece_col == 3 && g2.can_right == 0, "move right blocked by a jewel in the right column");
    g2.board[2 * 8 + 5] = 0;
    g2.board[0 * 8 + 3] = 4; /* row 0, left neighbor */
    { GameInput in = pad_mask(0x40); game_tick(&g2, &in); }
    CHECK(g2.piece_col == 3 && g2.can_left == 0, "move left blocked by a jewel in the left column");
    g2.board[0 * 8 + 3] = 0;
    g2.board[3 * 8 + 4] = 4; /* directly below the piece bottom (row 2 is the bottom cell) */
    { GameInput in = pad_none(); game_tick(&g2, &in); }
    CHECK(g2.can_fall == 0 && g2.piece_col == 3, "fall blocked by a jewel below");
    { GameInput in = pad_mask(0x80); game_tick(&g2, &in); }
    CHECK(g2.piece_col == 4 && g2.can_fall == 1, "a blocked fall still allows moving sideways");
}

static void test_das_softdrop_pause(void)
{
    /* DAS: holding right (from col 3) moves immediately and repeats 6 frames later; both fit before col 5 */
    Game g;
    start_ready(&g);
    int hold_start = 61;
    int moves[6];
    int nm = 0, prev_col = g.piece_col;
    for (int t = hold_start; t < hold_start + 14 && nm < 5; t++) {
        GameInput in = pad_mask(0x80);
        game_tick(&g, &in);
        if (g.piece_col != prev_col) { moves[nm++] = t; prev_col = g.piece_col; }
    }
    CHECK(nm == 2 && moves[0] == hold_start && moves[1] == hold_start + 6, "DAS: auto-repeat fires on the 7th held frame");
    CHECK(g.piece_col == 5, "DAS: two right moves reach column 5");
    /* release, then hold left: immediate move, then repeats every 8 frames */
    { GameInput in = pad_none(); game_tick(&g, &in); }
    int left_start = hold_start + 15;
    nm = 0; prev_col = g.piece_col;
    int lmoves[6];
    for (int t = left_start; t < left_start + 22 && nm < 5; t++) {
        GameInput in = pad_mask(0x40);
        game_tick(&g, &in);
        if (g.piece_col != prev_col) { lmoves[nm++] = t; prev_col = g.piece_col; }
    }
    CHECK(nm == 3 && lmoves[0] == left_start && lmoves[1] == left_start + 6 && lmoves[2] == left_start + 14,
          "DAS: left hold moves at once, repeats 6 then 8 frames later");
    CHECK(g.piece_col == 2, "DAS: three left moves land on column 2");

    /* soft drop: holding down changes the fall threshold to 2 frames */
    Game s;
    start_ready(&s);
    { GameInput in = pad_mask(0x20); game_tick(&s, &in); } /* tick 61: press down */
    CHECK(s.down_held == 0x04 && s.fall_reload == 2 && s.piece_row == 1, "soft drop: down press sets the reload to 2 frames");
    for (int k = 0; k < 7; k++) { GameInput in = pad_mask(0x20); game_tick(&s, &in); }
    CHECK(s.piece_row == 4, "soft drop: piece falls every 2 frames while down is held (4 rows in 8 frames)");
    { GameInput in = pad_none(); game_tick(&s, &in); }
    CHECK(s.fall_reload == s.speed, "soft drop: releasing down restores the normal speed");

    /* pause: Start toggles the pause flag; piece logic is frozen, the frame handler still runs */
    Game p;
    start_ready(&p);
    { GameInput in = pad_start_only(); game_tick(&p, &in); } /* tick 61 */
    CHECK(p.pause == 0xFF, "pause: Start toggles the pause flag");
    uint8_t row0 = p.piece_row, col0 = p.piece_col, timer0 = p.fall_timer, statue0 = p.statue_t;
    for (int k = 0; k < 10; k++) { GameInput in = pad_none(); game_tick(&p, &in); } /* ticks 62..71 */
    CHECK(p.piece_row == row0 && p.piece_col == col0, "pause: piece stays still");
    CHECK(p.fall_timer > timer0 && p.statue_t > statue0, "pause: frame handler counters keep running (side animations)");
    { GameInput in = pad_start_only(); game_tick(&p, &in); } /* tick 72 */
    CHECK(p.pause == 0, "pause: second Start resumes");
    for (int k = 0; k < 60; k++) { GameInput in = pad_none(); game_tick(&p, &in); }
    CHECK(p.piece_row > row0, "pause: play resumes after unpausing");
}

/* Run a lock from a synthetic board and return the number of ticks until the next piece spawns. */
static int run_synthetic_lock(Game *g, int max_ticks)
{
    int before = (int)g->piece_total;
    int ticks = 0;
    for (; ticks < max_ticks; ticks++) {
        GameInput in = pad_none();
        game_tick(g, &in);
        if ((int)g->piece_total > before) return ticks + 1;
    }
    return -1;
}

static void test_scoring_rules(void)
{
    /* 3 cells (color 1) in a row, locked at row 12: ACC = 0 + 3 x 100 = 300 (one clearing pass) */
    Game g;
    start_game(&g, 53);
    for (int t = 56; t <= 59; t++) { GameInput in = pad_none(); game_tick(&g, &in); }
    detach_piece_from_spawn(&g);
    g.board[12 * 8 + 1] = 1; g.board[12 * 8 + 2] = 1; g.board[12 * 8 + 3] = 1;
    g.board[100] = 5; g.board[108] = 1; g.board[116] = 3; /* piece top/mid/bot at row 12..14, column 4 */
    g.top = 5; g.mid = 1; g.bot = 3; g.piece_row = 12; g.piece_col = 3;
    g.fall_timer = 0x3F;
    int ticks = run_synthetic_lock(&g, 200);
    CHECK(ticks == 87, "clear: three-in-a-row lock resolves and spawns the next piece after 87 ticks (85 animation + cleanup)");
    CHECK(digit_value(&g, DIG_SCORE, 7) == 300, "clear: score 300 for three cells of color 1");
    CHECK(digit_value(&g, DIG_JEWELRY, 5) == 3, "clear: jewel counter 3");
    CHECK(digit_value(&g, DIG_MULT, 8) == 400, "clear: multiplier doubled twice (100 -> 400)");
    CHECK(digit_value(&g, DIG_BASE, 3) == 110, "clear: chain bonus raises the base value to 110");
    CHECK(g.seventy == 3 && g.digits[DIG_BASE + 1] == 1, "clear: 70-counter 3, chain tens digit 1");
    CHECK(g.clear_passes == 1 && g.sfx_total[SND_CLEAR] == 6, "clear: one clearing pass, six jingles");
    CHECK(g.piece_total == 2 && g.piece_row == 0 && g.top == 6 && g.mid == 6 && g.bot == 6, "clear: new piece from the preview");

    /* no clear: base tens drop by two; multiplier copies the base at lock start and doubles once */
    Game n;
    start_game(&n, 53);
    for (int t = 56; t <= 59; t++) { GameInput in = pad_none(); game_tick(&n, &in); }
    detach_piece_from_spawn(&n);
    n.digits[DIG_BASE + 1] = 3;
    n.board[100] = 5; n.board[108] = 1; n.board[116] = 3;
    n.top = 5; n.mid = 1; n.bot = 3; n.piece_row = 12; n.piece_col = 3; n.fall_timer = 0x3F;
    int tn = run_synthetic_lock(&n, 20);
    CHECK(tn == 2, "no clear: lock resolves in two frames (first scan, then cleanup/spawn)");
    CHECK(digit_value(&n, DIG_SCORE, 7) == 0 && n.digits[DIG_BASE + 1] == 1, "no clear: base tens digit 3 -> 1, score unchanged");
    CHECK(digit_value(&n, DIG_MULT, 8) == 260 && n.chain_cleared == 0, "no clear: multiplier 130 doubled once = 260, no chain flag");

    /* 4 cells: blocks add 2,1,1,1 multiplier steps (the extra step count follows the remaining cell count) */
    Game c4;
    start_game(&c4, 53);
    for (int t = 56; t <= 59; t++) { GameInput in = pad_none(); game_tick(&c4, &in); }
    detach_piece_from_spawn(&c4);
    for (int col = 1; col <= 4; col++) c4.board[12 * 8 + col] = 2;
    c4.board[108] = 3; c4.board[116] = 4; /* cells below the matched row */
    c4.top = 2; c4.mid = 3; c4.bot = 4; c4.piece_row = 12; c4.piece_col = 3; c4.fall_timer = 0x3F;
    (void)run_synthetic_lock(&c4, 300);
    CHECK(digit_value(&c4, DIG_SCORE, 7) == 500, "clear 4 cells: 2+1+1+1 = 5 multiplier steps -> 500");
    CHECK(digit_value(&c4, DIG_JEWELRY, 5) == 4 && c4.seventy == 4, "clear 4 cells: jewel counter and 70-counter +4");

    /* 5 cells: blocks add 3,2,1,1,1 = 8 multiplier steps */
    Game c5;
    start_game(&c5, 53);
    for (int t = 56; t <= 59; t++) { GameInput in = pad_none(); game_tick(&c5, &in); }
    detach_piece_from_spawn(&c5);
    for (int col = 1; col <= 5; col++) c5.board[12 * 8 + col] = 2;
    c5.board[108] = 3; c5.board[116] = 4;
    c5.top = 2; c5.mid = 3; c5.bot = 4; c5.piece_row = 12; c5.piece_col = 3; c5.fall_timer = 0x3F;
    (void)run_synthetic_lock(&c5, 300);
    CHECK(digit_value(&c5, DIG_SCORE, 7) == 800, "clear 5 cells: 3+2+1+1+1 = 8 multiplier steps -> 800");

    /* height bonus: locked at row 8 gives 12 - 8 = 4 extra points on top of the multiplier adds */
    Game hb;
    start_game(&hb, 53);
    for (int t = 56; t <= 59; t++) { GameInput in = pad_none(); game_tick(&hb, &in); }
    detach_piece_from_spawn(&hb);
    hb.board[8 * 8 + 2] = 2; hb.board[8 * 8 + 3] = 2;
    hb.board[8 * 8 + 4] = 2; hb.board[9 * 8 + 4] = 3; hb.board[10 * 8 + 4] = 4;
    hb.board[11 * 8 + 4] = 1; /* support below the piece bottom (row 10 is the bottom cell) */
    hb.top = 2; hb.mid = 3; hb.bot = 4; hb.piece_row = 8; hb.piece_col = 3; hb.fall_timer = 0x3F;
    (void)run_synthetic_lock(&hb, 300);
    CHECK(digit_value(&hb, DIG_SCORE, 7) == 304, "clear at row 8: height bonus 4 + 3 x 100 = 304");
}

static void test_diagonals_and_vertical(void)
{
    Game v;
    start_game(&v, 53);
    for (int t = 56; t <= 59; t++) { GameInput in = pad_none(); game_tick(&v, &in); }
    detach_piece_from_spawn(&v);
    /* column 4: rows 10,11,12,13 = color 3 where rows 12 and 13 come from the piece top and middle */
    for (int r = 10; r <= 13; r++) v.board[r * 8 + 4] = 3;
    v.board[14 * 8 + 4] = 5; /* something else below */
    v.top = 3; v.mid = 3; v.bot = 5; v.piece_row = 12; v.piece_col = 3; v.fall_timer = 0x3F;
    (void)run_synthetic_lock(&v, 300);
    CHECK(digit_value(&v, DIG_SCORE, 7) == 500, "vertical four in a column scores 5 multiplier steps (500)");

    Game dg;
    start_game(&dg, 53);
    for (int t = 56; t <= 59; t++) { GameInput in = pad_none(); game_tick(&dg, &in); }
    detach_piece_from_spawn(&dg);
    /* diagonal: (row 10, col 2), (row 11, col 3), piece top (row 12, col 4) = color 2 */
    dg.board[10 * 8 + 2] = 2; dg.board[11 * 8 + 3] = 2; dg.board[12 * 8 + 4] = 2;
    dg.board[13 * 8 + 4] = 3; dg.board[14 * 8 + 4] = 4;
    dg.top = 2; dg.mid = 3; dg.bot = 4; dg.piece_row = 12; dg.piece_col = 3; dg.fall_timer = 0x3F;
    (void)run_synthetic_lock(&dg, 300);
    CHECK(digit_value(&dg, DIG_SCORE, 7) == 300, "diagonal three (down-right) clears and scores 300");

    Game dg2;
    start_game(&dg2, 53);
    for (int t = 56; t <= 59; t++) { GameInput in = pad_none(); game_tick(&dg2, &in); }
    detach_piece_from_spawn(&dg2);
    /* anti-diagonal: (row 10, col 6), (row 11, col 5), piece top (row 12, col 4) = color 2 */
    dg2.board[10 * 8 + 6] = 2; dg2.board[11 * 8 + 5] = 2; dg2.board[12 * 8 + 4] = 2;
    dg2.board[13 * 8 + 4] = 3; dg2.board[14 * 8 + 4] = 4;
    dg2.top = 2; dg2.mid = 3; dg2.bot = 4; dg2.piece_row = 12; dg2.piece_col = 3; dg2.fall_timer = 0x3F;
    (void)run_synthetic_lock(&dg2, 300);
    CHECK(digit_value(&dg2, DIG_SCORE, 7) == 300, "diagonal three (down-left) clears and scores 300");
}

static void test_rainbow_direct_clear(void)
{
    Game g;
    start_game(&g, 53);
    for (int t = 56; t <= 59; t++) { GameInput in = pad_none(); game_tick(&g, &in); }
    detach_piece_from_spawn(&g);
    /* rainbow piece (7,7,7) at rows 11..13, column 4; below it a 4; plus more 4s and 7s on row 14 */
    g.board[11 * 8 + 4] = 7; g.board[12 * 8 + 4] = 7; g.board[13 * 8 + 4] = 7;
    g.board[14 * 8 + 4] = 4;             /* the color that is cleared together with all rainbow cells */
    g.board[14 * 8 + 1] = 4; g.board[14 * 8 + 2] = 4; g.board[14 * 8 + 6] = 7;
    g.board[7 * 8 + 3] = 4;              /* a 4 higher up in column 3 */
    g.top = 7; g.mid = 7; g.bot = 7; g.piece_row = 11; g.piece_col = 3; g.fall_timer = 0x3F;
    int ticks = run_synthetic_lock(&g, 300);
    CHECK(ticks == 87, "rainbow direct clear: lock resolves in 87 ticks");
    /* masked cells: 3 piece cells + below 4 + two 4s on row 14 + the 7 at col 6 + the 4 at row 7 col 3 = 8 cells */
    CHECK(g.clear_passes == 1 && g.seventy == 8, "rainbow direct clear: clears the color below and every rainbow cell (8 cells)");
    CHECK(digit_value(&g, DIG_JEWELRY, 5) == 8, "rainbow direct clear: jewel counter 8");
    /* C = 8: 5+4+3+2+1+1+1+1 = 18 extra steps + 8 base steps = 26? computed: 8 + (5+4+3+2+1 for counts 8..4) = 23,
     * height bonus 12 - 11 = 1 -> 2300 + 1 = 2301 */
    CHECK(digit_value(&g, DIG_SCORE, 7) == 2301, "rainbow direct clear: score 2301 (height bonus 1 + 23 x 100)");
    CHECK(g.rainbow_flag == 1, "rainbow lock: sets the rainbow level flag");
    CHECK(g.top == 6 && g.mid == 6 && g.bot == 6 && g.piece_total == 2, "rainbow lock: new normal piece from the preview");
    GameInput in = pad_none();
    game_tick(&g, &in); /* level frame A */
    CHECK(g.rainbow_level == 1 && g.speed == 0x34 && g.rainbow_flag == 0, "rainbow level: next frame raises the level, speed 0x34");
    CHECK(g.palette[3] == 0x35, "rainbow level: level frame still shows the old live color 3 (0x35)");
    int music_tick = -1;
    for (int k = 1; k <= 30; k++) {
        game_tick(&g, &in);
        (void)game_take_sfx(&g);
        int mu = game_take_music(&g);
        if (mu == 1 && music_tick < 0) music_tick = k; /* relative to the level frame */
    }
    CHECK(g.palette[3] != 0x35 && music_tick == 15, "rainbow level: palette changes next frame, track 1 starts 15 frames after the level frame");
}

static void test_gameover_continue_and_reset(void)
{
    /* overflow: a full stack in column 2 (rows 1..14) survives gravity, the lock of a new piece
     * then finds the top rows non-empty and starts the game-over fill */
    Game g;
    start_game(&g, 53);
    for (int t = 56; t <= 59; t++) { GameInput in = pad_none(); game_tick(&g, &in); }
    detach_piece_from_spawn(&g);
    for (int r = 1; r <= 14; r++) g.board[r * 8 + 2] = (uint8_t)((r & 1) ? 1 : 2);
    g.board[100] = 5; g.board[108] = 6; g.board[116] = 5;
    g.top = 5; g.mid = 6; g.bot = 5; g.piece_row = 12; g.piece_col = 3; g.fall_timer = 0x3F;
    for (int k = 0; k < 400 && g.main_state != ST_GAMEOVER_WAIT; k++) {
        GameInput in = pad_none(); game_tick(&g, &in);
    }
    CHECK(g.main_state == ST_GAMEOVER_WAIT, "game over: stacked column overflow reaches the caption loop");
    CHECK(g.sfx_total[SND_GAMEOVER] == 12, "game over: twelve column-gap noise effects");
    CHECK(g.sfx_total[SND_LAND] == 1, "game over: one landing sound");
    /* board rows 2..14, columns 0..6 are filled with rainbow values 7 */
    int fill_ok = 1;
    for (int r = 2; r <= 14; r++)
        for (int c = 0; c <= 6; c++)
            if (g.board[r * 8 + c] != 7) fill_ok = 0;
    CHECK(fill_ok, "game over: the stack fills with rainbow jewels from the bottom");
    /* caption appears every 32 frames, alternating on bit 5 */
    int cap_on = 0, cap_off = 0;
    for (int k = 0; k < 100; k++) {
        GameInput in = pad_none(); game_tick(&g, &in);
        if (g.q_count == 0x0A) {
            int on = 1;
            for (int i = 0; i < 10; i++) if (g.q_data[i] != ((g.frame & 0x20) ? GAMEOVER_TEXT[i] : 0)) on = 0;
            if (on && g.q_hi[0] == 0x20 && g.q_lo[0] == 0xE7 && g.q_lo[9] == 0xF0) {
                if (g.frame & 0x20) cap_on++; else cap_off++;
            }
        }
    }
    CHECK(cap_on >= 1 && cap_off >= 1, "game over: caption blinks between letters and blanks");

    /* hidden continue path: Start newly pressed while Select and Right are held -> held mask 0x31 */
    Game c = g;
    { GameInput in = pad_none(); in.select = true; in.start = true; in.right = true; game_tick(&c, &in); }
    CHECK(c.main_state == ST_CONTINUE_WAIT && c.title_flag == 1, "continue path: enters the wait state");
    int saved_ok = 1;
    for (int i = 0; i < 0x30; i++) if (c.sprites[i] != DATA_E000[0x871 + i]) saved_ok = 0;
    for (int i = 0x30; i < 256; i++) if (c.sprites[i] != 0) saved_ok = 0;
    CHECK(saved_ok, "continue path: shows the saved 12-sprite caption set");
    int board_zero = 1;
    for (int i = 0; i < 128; i++) if (c.board[i] != 0) board_zero = 0;
    CHECK(board_zero && c.q_count == 0, "continue path: board cleared");
    { GameInput in = pad_none(); game_tick(&c, &in); } /* release buttons: latches clear */
    { GameInput in = pad_start_only(); game_tick(&c, &in); } /* fresh Start ends the wait and resumes in the same frame */
    CHECK(c.pause == 0 && c.main_state == ST_PLAY && c.title_flag == 0 && c.piece_total == g.piece_total + 1,
          "continue path: Start resumes with a fresh piece");
    CHECK(c.top == 6 && c.piece_row == 0 && c.piece_col == 3, "continue path: piece from the preview at the spawn position");

    /* reset path: Start newly pressed without the Select+Right combination -> title, hi-score kept */
    Game r = g;
    for (int i = 0; i < 8; i++) r.digits[DIG_SCORE + i] = (uint8_t)(2 + i);
    r.hiscore[0] = 1;
    { GameInput in = pad_start_only(); game_tick(&r, &in); }
    CHECK(r.main_state == ST_TITLE_WAIT && r.title_flag == 0x83 && r.scroll_x == 0xED, "reset path: returns to the title");
    int hi_ok = 1;
    for (int i = 0; i < 8; i++) if (r.hiscore[i] != (uint8_t)(2 + i)) hi_ok = 0;
    CHECK(hi_ok, "reset path: new score is saved as hi-score");
    CHECK(r.map[0x32E] == 0xD8 && r.map[0x334] == 0xD2, "reset path: title shows the saved hi-score digits (MSB first)");
    CHECK(r.piece_total == 0 && r.rng_lo == 0xAC && r.rng_hi == 0xAC, "reset path: fresh title state");
}

static void test_map_queue_and_attrs(void)
{
    /* preview + board diff writes reach the tile map after the next frame's flush */
    Game g;
    start_ready(&g);
    CHECK(g.q_count == 0x1E, "queue: at most six cells (30 writes) are queued per frame");
    uint16_t addr0 = (uint16_t)((g.q_hi[0] << 8) | g.q_lo[0]);
    CHECK(addr0 == 0x2042, "queue: first queued write is the preview top-left cell at map row 2 column 2");
    GameInput in = pad_none();
    game_tick(&g, &in); /* tick 61: the queue filled at tick 60 is flushed, new writes are queued */
    CHECK(g.q_count == 0x1E && g.q_hi[0] == 0x20 && g.q_lo[0] == 0x0C,
          "queue: after the flush the next board cell (row 0, tile column 12) heads the new queue");
    /* tick 61 flushed the queue filled at tick 60: preview color 6 = tiles F8..FB, attribute byte 0xC0 */
    CHECK(g.map[0x042] == 0xF8 && g.map[0x043] == 0xF9 && g.map[0x062] == 0xFA && g.map[0x063] == 0xFB,
          "queue: preview cell color 6 tiles F8,F9,FA,FB written to the map");
    CHECK(g.map[0x3C0] == 0xC0 && g.attr_shadow[0] == 0xC0, "queue: preview attribute written to the shadow and the map");
    CHECK(g.map[0x06] == 0x00 && g.map[0x26] == 0x02 && g.map[0x27] == 0x02,
          "queue: an empty cell in the top playfield row uses the 0,0,2,2 tile pattern");
    /* palette byte 3 is forced black while the clear mask value is non-zero */
    g.last_mask_val = 1;
    game_tick(&g, &in);
    CHECK(g.palette[3] == 0x30, "palette: color 3 turns black during a clear");
    g.last_mask_val = 0;
    game_tick(&g, &in);
    CHECK(g.palette[3] == PALETTE_RAINBOW[3], "palette: color 3 restored after the clear");
}

static void test_fuzz(void)
{
    static const uint32_t seeds[3] = { 1u, 0x1234567u, 0xDEADBEEFu };
    int states_ok = 1, values_ok = 1;
    uint32_t total_locks = 0, total_pieces = 0, total_clears = 0;
    for (int s = 0; s < 3; s++) {
        Game g;
        game_init(&g);
        uint32_t rnd = seeds[s];
        for (int t = 0; t < 6000; t++) {
            rnd = rnd * 1664525u + 1013904223u;
            uint8_t m = 0;
            if ((rnd >> 8) & 0x1F) {
                if (((rnd >> 13) & 3) == 0) m |= 0x01;       /* A */
                if (((rnd >> 15) & 7) == 0) m |= 0x02;       /* B */
                if (((rnd >> 18) & 7) == 0) m |= 0x04;       /* select */
                if (((rnd >> 21) & 3) == 0) m |= 0x80;       /* right */
                if (((rnd >> 23) & 3) == 0) m |= 0x40;       /* left */
                if (((rnd >> 25) & 7) == 0) m |= 0x20;       /* down */
            }
            if (t == 10) m |= 0x08;                          /* start the game */
            GameInput in = pad_mask(m);
            game_tick(&g, &in);
            (void)game_take_sfx(&g);
            (void)game_take_music(&g);
            if (g.main_state == ST_HALT) states_ok = 0;
            if (g.main_state == ST_GAMEOVER_WAIT || g.main_state == ST_GAMEOVER_FILL) {
                /* reached game over: restart from the title and keep fuzzing */
                game_init(&g);
                continue;
            }
            if (g.main_state == ST_PLAY && g.piece_col > 5) values_ok = 0;
            if (g.q_count > 0x20) values_ok = 0;
            for (int i = 0; i < 128; i++) if (g.board[i] > 7) values_ok = 0;
            for (int i = 0; i < 56; i++) if (g.digits[i] > 9) values_ok = 0;
        }
        total_locks += g.lock_total;
        total_pieces += g.piece_total;
        total_clears += g.clear_passes;
    }
    CHECK(states_ok, "fuzz: no halt state reached");
    CHECK(values_ok, "fuzz: board values 0..7, digits 0..9, queue bounded, column 0..5");
    CHECK(total_locks > 5 && total_pieces > 5, "fuzz: pieces spawn and lock");
    CHECK(total_clears > 0, "fuzz: random play produced at least one clear");
}

int main(void)
{
    ref_trace1();
    ref_clear();
    ref_play();
    ref_level();
    ref_go();
    test_boot_title();
    test_start_timing();
    test_piece_controls();
    test_das_softdrop_pause();
    test_scoring_rules();
    test_diagonals_and_vertical();
    test_rainbow_direct_clear();
    test_gameover_continue_and_reset();
    test_map_queue_and_attrs();
    test_fuzz();
    printf("RESULT: pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
