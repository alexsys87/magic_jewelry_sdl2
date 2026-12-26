#ifndef GAME_H
#define GAME_H

/*
 * game.h -- Magic Jewelry game logic (no SDL, no rendering).
 *
 * One game_tick() is one 60 Hz frame: the vertical-blank handler runs first, then the
 * main loop advances until it has to wait for the next frame.  The state layout and
 * the routines mirror the original program flow one to one (8-bit math, BCD digit
 * groups, the same lookup tables and quirks) so traces can be compared directly.
 */
#include <stdint.h>
#include <stdbool.h>

typedef struct {
    bool up, down, left, right, a, b, start, select;
} GameInput;

/* Sound effect slots, matching the original sound triggers. */
enum { SND_ROTATE = 0, SND_LAND, SND_GAMEOVER, SND_CLEAR, SND_COUNT };
enum { MUSIC_TRACKS = 16 };

/* Digit groups inside digits[56] (7 groups x 8 digits, least significant first). */
enum {
    DIG_SCRATCH = 0,  /* constant 1, also popup scratch */
    DIG_SCORE = 8,    /* 7 visible digits */
    DIG_JEWELRY = 16, /* 5 visible digits */
    DIG_LEVEL = 24,   /* 3 visible digits */
    DIG_ACC = 32,     /* accumulated points of the current clear pass */
    DIG_MULT = 40,    /* current multiplier */
    DIG_BASE = 48     /* base value: 100 + 10 * chain (tens at +1, hundreds at +2) */
};

/* Main loop states (resumable waits replace the original blocking loops). */
enum {
    ST_TITLE_WAIT = 0,
    ST_BUILD_BUSY,
    ST_PLAY,
    ST_CHAIN,          /* lock / match / clear chain (may wait inside the clear animation) */
    ST_GAMEOVER_FILL,
    ST_GAMEOVER_WAIT,
    ST_CONTINUE_WAIT,
    ST_LEVEL_BUSY,     /* level-up check over the data block, then the rainbow piece spawns */
    ST_HALT
};

typedef struct {
    /* playfield and working buffers */
    uint8_t board[128];         /* 16 rows x 8 cols, row*8+col: board (0380) */
    uint8_t prev_board[128];    /* last values sent to the tile map (0300) */
    uint8_t mask[128];          /* cells taking part in the current clear (0400) */
    uint8_t temp[128];          /* gravity buffer (0480) */
    uint8_t attr_shadow[64];    /* palette attribute bytes of the map (0500) */
    uint8_t q_hi[32], q_lo[32], q_data[32]; /* pending map writes (0540, 0560, 00A7) */
    uint8_t q_count;            /* number of pending writes (0055) */
    uint8_t title_tiles[96];    /* copied tile rows used by the title pattern (0580) */
    uint8_t map[1024];          /* tile map + attribute bytes (2000..23FF) */
    uint8_t palette[32];        /* live colors (3F00..3F1F) */
    uint8_t sprites[256];       /* sprite table shadow (0200..02FF) */
    uint8_t save_sprites[256];  /* saved table for the continue path */
    uint16_t vram_addr;         /* tile-map address port */

    /* display state */
    uint8_t ppu_ctrl;           /* 0040 */
    uint8_t ppu_mask;           /* 0041 */
    uint8_t scroll_y;           /* 0042 */
    uint8_t scroll_x;           /* 0043 */
    uint8_t nmi_on;             /* frame handler enabled (control bit 7) */

    /* timers, flags and counters */
    uint8_t ptr_lo, ptr_hi;     /* streaming read pointer (0028/0029) */
    uint8_t scratch0, scratch1; /* generator output bytes (0000/0001) */
    uint8_t btn_latch[8];       /* per-button press latch (0033..003A) */
    uint8_t pressed;            /* newly pressed buttons (003B) */
    uint8_t held;               /* held buttons (003C) */
    uint8_t das[2];             /* [0] = left, [1] = right auto-repeat counters (003D/003E) */
    uint8_t pause;              /* 0 or FF (003F) */
    uint8_t rng_lo, rng_hi;     /* generator state (0044/0045) */
    uint8_t title_flag;         /* non-zero on title/attract (0046) */
    uint8_t frame;              /* frame counter (0047) */
    uint8_t statue_t;           /* 0048 */
    uint8_t walker_t;           /* 0049 */
    uint8_t cloud_timer[10];    /* 004A..0053 */
    uint8_t piece_col;          /* 0056 */
    uint8_t piece_row;          /* 0057 */
    uint8_t land_row;           /* 0058 */
    uint8_t fall_timer;         /* 0059 */
    uint8_t fall_reload;        /* 005A */
    uint8_t speed;              /* 005B */
    uint8_t top, mid, bot;      /* current piece colors (005C..005E) */
    uint8_t preview[3];         /* next piece colors (005F..0061) */
    uint8_t can_right;          /* 0062 */
    uint8_t can_left;           /* 0063 */
    uint8_t can_fall;           /* 0064 */
    uint8_t down_held;          /* 0065 */
    uint8_t last_mask_val;      /* 0066 */
    uint8_t chain_cleared;      /* 0067 */
    uint8_t match_count;        /* 0068 */
    uint8_t anim_counter;       /* 0069 */
    uint8_t popup_offset;       /* 006A */
    uint8_t preview_flag;       /* 006B */
    uint8_t rainbow_flag;       /* 006C */
    uint8_t rainbow_level;      /* 006D */
    uint8_t seventy;            /* 006E */
    uint8_t digits[56];         /* 006F..00A6 */
    uint8_t hiscore[8];         /* best score digits (07F0..07F7) */
    uint8_t work_1a;            /* 001A: title color / clear animation counter */
    uint8_t work_1b;            /* 001B: title column index */

    /* resumable main loop */
    uint8_t main_state;
    uint8_t build_wait;
    uint8_t level_wait;         /* frames left in the level-up data check */
    uint8_t chain_started;      /* lock entry done (multiplier copied, chain flag cleared) */
    uint8_t chain_first;        /* first scan of a fresh lock (its work spans one frame) */
    uint8_t e9e9_phase;         /* 0 = at clear pass start, 1 = inside clear animation */
    uint8_t anim_wait;          /* animation waits for (anim_counter & 7) == 0 */
    uint8_t gameover_y;         /* game-over fill cursor */
    uint8_t go_wait;            /* fill step waits for anim_counter >= 2 */

    /* audio events for the platform layer */
    uint8_t sfx_events;         /* bit mask of SND_* triggered since last take */
    int8_t music_req;           /* -1 = none, else track index to start */
    uint8_t music_track;        /* current track index */
    uint8_t music_countdown;    /* frames until the queued track's first note */

    /* counters for tests */
    uint32_t sfx_total[SND_COUNT];
    uint32_t music_total;
    uint32_t piece_total;
    uint32_t lock_total;
    uint32_t clear_passes;
    uint32_t frame_total;
} Game;

/* Reset everything and build the title/attract screen (attract mode plays by itself). */
void game_init(Game *g);
/* Advance one 60 Hz frame using the buttons held during that frame. */
void game_tick(Game *g, const GameInput *in);
/* Take pending sound triggers (bit mask of 1u << SND_*), clears them. */
int game_take_sfx(Game *g);
/* Take pending music request (track index or -1), clears it. */
int game_take_music(Game *g);
/* True while the game is in its own pause (pause flag set). */
bool game_paused(const Game *g);

#endif /* GAME_H */
