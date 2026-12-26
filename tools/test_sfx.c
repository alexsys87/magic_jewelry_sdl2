/*
 * test_sfx.c -- audio bank sanity check (no audio device needed).
 *
 * Decodes every 22.05 kHz mono 4-bit IMA ADPCM WAV embedded in sfx_pcm.h / music_pcm.h,
 * checks rates, lengths, peaks and loop seams, then exercises the mixer API without an
 * audio device.
 *
 * Build: powershell -NoProfile -ExecutionPolicy Bypass -File build-tool.ps1 -ProjDir . -Sources "tools\test_sfx.c,src\sfx.c"
 */
#define SDL_MAIN_HANDLED
#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include "sfx.h"
#include "sfx_pcm.h"
#include "music_pcm.h"

static const char *SFX_NAMES[4] = { "rotate", "land", "gameover", "clear" };
/* music loop lengths in 60 Hz frames (from the captured register stream periods) */
static const int MUSIC_PERIOD_FRAMES[16] = {
    2605, 3001, 2521, 2017, 2689, 2689, 3109, 2801, 2605, 3001, 2521, 3001, 2233, 3001, 2521, 2017
};
static const double FRAME_RATE = 60.0988;

static int sfx_peak(const Sint16 *d, Uint32 n)
{
    int pk = 0;
    for (Uint32 i = 0; i < n; i++) {
        int v = d[i] < 0 ? -d[i] : d[i];
        if (v > pk) pk = v;
    }
    return pk;
}

int main(void)
{
    int pass = 0, fail = 0;
    printf("SND_WAV_COUNT=%d MUSIC_WAV_COUNT=%d RATE=%d\n", SND_WAV_COUNT, MUSIC_WAV_COUNT, SFX_SAMPLE_RATE);

    if (SND_WAV_COUNT != 4) fail++; else pass++;
    if (MUSIC_WAV_COUNT != 16) fail++; else pass++;

    /* ---- SFX: short one-shot clips ---- */
    for (int i = 0; i < SND_WAV_COUNT && i < 4; i++) {
        const SndWav *c = &SND_WAV_TABLE[i];
        Sint16 *pcm = NULL;
        Uint32 count = 0, rate = 0;
        if (!c->data || !c->size || !sfx_wav_decode(c->data, c->size, &pcm, &count, &rate)) {
            printf("  SFX %d %-9s DECODE FAILED\n", i, SFX_NAMES[i]);
            fail++;
            continue;
        }
        double dur = (double)count / (double)rate;
        int pk = sfx_peak(pcm, count);
        int ok = (rate == SFX_SAMPLE_RATE && count == c->samples &&
                  dur >= 0.10 && dur <= 0.40 && pk >= 19000 && pk <= 32767 && abs(pcm[0]) < 8000);
        printf("  SFX %d %-9s %6.3f s  %6u B  %6u smp  peak %5d  %s\n",
               i, SFX_NAMES[i], dur, c->size, count, pk, ok ? "ok" : "BAD");
        SDL_free(pcm);
        if (ok) pass++; else fail++;
    }

    /* ---- music: loops, expected durations, PCM-only size sanity, seamless seam ---- */
    Uint32 total_bytes = 0;
    for (int i = 0; i < SND_WAV_COUNT; i++) total_bytes += SND_WAV_TABLE[i].size;
    for (int i = 0; i < MUSIC_WAV_COUNT && i < 16; i++) {
        const MusicWav *m = &MUSIC_WAV_TABLE[i];
        Sint16 *pcm = NULL;
        Uint32 count = 0, rate = 0;
        total_bytes += m->size;
        if (!m->data || !m->size || !sfx_wav_decode(m->data, m->size, &pcm, &count, &rate)) {
            printf("  MUSIC %2d DECODE FAILED\n", i);
            fail++;
            continue;
        }
        double dur = (double)count / (double)rate;
        double expect = (double)MUSIC_PERIOD_FRAMES[i] / FRAME_RATE;
        int pk = sfx_peak(pcm, count);
        int seam = abs((int)pcm[0] - (int)pcm[count - 1]);
        int max_step = 0;
        for (Uint32 k = 1; k < count; k++) {
            int st = abs((int)pcm[k] - (int)pcm[k - 1]);
            if (st > max_step) max_step = st;
        }
        int ok = (rate == SFX_SAMPLE_RATE && count == m->samples &&
                  dur > expect - 0.8 && dur < expect + 0.8 &&
                  pk >= 14000 && pk <= 19000 && seam <= max_step);
        printf("  MUSIC %2d %6.2f s (loop %7.2f s)  %7u B  %7u smp  peak %5d  seam %4d (max step %5d)  %s\n",
               i, dur, expect, m->size, count, pk, seam, max_step, ok ? "ok" : "BAD");
        SDL_free(pcm);
        if (ok) pass++; else fail++;
    }
    printf("  ADPCM bank: %.2f MB (44.1 kHz 16-bit PCM equivalent ~%.2f MB, ratio %.1fx)\n",
           total_bytes / 1048576.0, total_bytes * 8.0 / 1048576.0, 8.0);
    if (total_bytes < 8u * 1024u * 1024u) pass++; else fail++;

    /* ---- API safety without an audio device ---- */
    int api_ok = 1;
    if (sfx_available()) api_ok = 0;
    sfx_play(0); sfx_play(-1); sfx_play(9999); sfx_play_priority(2);
    sfx_music_play_wav(MUSIC_WAV_TABLE[0].data, MUSIC_WAV_TABLE[0].size, 0.9f);
    sfx_music_play_wav_intro(MUSIC_WAV_TABLE[0].data, MUSIC_WAV_TABLE[0].size,
                             MUSIC_WAV_TABLE[1].data, MUSIC_WAV_TABLE[1].size, 0.9f);
    sfx_music_play_wav_once(MUSIC_WAV_TABLE[2].data, MUSIC_WAV_TABLE[2].size, 0.9f);
    sfx_music_play_wav(NULL, 0, 0.5f);
    sfx_music_play_wav_intro(NULL, 0, MUSIC_WAV_TABLE[0].data, MUSIC_WAV_TABLE[0].size, 0.5f);
    sfx_music_play_wav_once(NULL, 0, 0.5f);
    sfx_music_stop();
    sfx_music_set_frozen(1); sfx_music_set_frozen(0);
    sfx_stop_voices();
    if (sfx_load_wav(-1, SND_WAV_TABLE[0].data, SND_WAV_TABLE[0].size) ||
        sfx_load_wav(0, NULL, 10) || sfx_load_wav(0, SND_WAV_TABLE[0].data, 0) ||
        sfx_load_pcm(0, NULL, 0)) api_ok = 0;
    if (!sfx_load_wav(0, SND_WAV_TABLE[0].data, SND_WAV_TABLE[0].size)) api_ok = 0;
    if (sfx_load_pcm(1, NULL, 1)) api_ok = 0; /* NULL rejected, must not crash */
    sfx_play(0);
    sfx_reset();
    sfx_shutdown();
    printf("  API safety without device: %s\n", api_ok ? "ok" : "BAD");
    if (api_ok) pass++; else fail++;

    printf("RESULT: pass=%d fail=%d\n", pass, fail);
    return fail ? 1 : 0;
}
