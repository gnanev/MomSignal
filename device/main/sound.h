#pragma once

#include <stdbool.h>
#include <stdint.h>

/** Initializes looping WAV playback on the GPIO26 DAC. */
void sound_init(void);

/** Starts or stops the ringing sound. */
void sound_set_enabled(bool enabled);

/** Sets playback amplitude from 0 (mute) through 10 (original WAV level). */
void sound_set_volume(uint8_t volume);

/** Returns the current playback volume from 0 through 10. */
uint8_t sound_get_volume(void);
