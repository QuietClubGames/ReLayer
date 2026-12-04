#pragma once
#include <stdint.h>

int  audio_init(int rate);
void audio_push(const int16_t *stereo, int frames);
int  audio_queued(void);    /* buffers waiting to play, -1 if audio is off */
/* Sound output (menu, Sound): the PC's playback devices by the whole name Windows shows, and switching to one
 * straight away ("" or a device that isn't there = Windows' default). */
int  audio_device_count(void);
const char *audio_device_name(int index);
void audio_set_device(const char *name);    /* does nothing unless it changed */
void audio_pause(int on);                   /* Pause in the background: hold the sound card */

int  wav_open(const char *path, int rate);
void wav_write(const int16_t *stereo, int frames);
void wav_close(void);
