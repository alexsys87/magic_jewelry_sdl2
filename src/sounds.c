#include "sounds.h"
#include "sfx.h"
#include "sfx_pcm.h"
#include "music_pcm.h"

#define MUSIC_GAIN 0.90f

void sounds_init(void)
{
    for (int i = 0; i < SND_WAV_COUNT; i++) {
        if (SND_WAV_TABLE[i].data != NULL && SND_WAV_TABLE[i].size > 0) {
            sfx_load_wav(i, SND_WAV_TABLE[i].data, SND_WAV_TABLE[i].size);
        }
    }
}

void sounds_play_mask(int mask)
{
    for (int i = 0; i < SND_COUNT; i++) {
        if (mask & (1 << i)) {
            sfx_play(i);
        }
    }
}

void sounds_music_start(int track)
{
    if (track < 0 || track >= MUSIC_WAV_COUNT) {
        return;
    }
    const MusicWav *m = &MUSIC_WAV_TABLE[track];
    if (m->data != NULL && m->size > 0) {
        sfx_music_play_wav(m->data, m->size, MUSIC_GAIN);
    }
}

void sounds_music_freeze(bool frozen)
{
    sfx_music_set_frozen(frozen ? 1 : 0);
}

void sounds_stop_voices(void)
{
    sfx_stop_voices();
}
