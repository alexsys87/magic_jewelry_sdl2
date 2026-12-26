#ifndef SOUNDS_H
#define SOUNDS_H

/* sounds.h -- audio bank glue: installs the pre-rendered clips and starts playback. */
#include <stdbool.h>
#include "game.h"

/* Load every effect clip (decoded once into memory) and prepare music. */
void sounds_init(void);
/* Play all effects whose bit is set in the mask (1u << SND_*). */
void sounds_play_mask(int mask);
/* Start (or keep playing) a music track from the pre-rendered loop. */
void sounds_music_start(int track);
/* Pause/resume the music position (silences one-shot voices on pause entry). */
void sounds_music_freeze(bool frozen);
void sounds_stop_voices(void);

#endif /* SOUNDS_H */
