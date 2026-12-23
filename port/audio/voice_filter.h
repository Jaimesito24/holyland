/* The PS2's sound for the conversations' recordings (voice_filter.c) */
#pragma once

#include <stdint.h>

/* The sample rate a filter (PORT_VOICE_FILTER_, port/settings.h) wants its recording in; 0: none, played as it is */
int port_voice_filter_rate(int filter);
/* How many 48 kHz frames `count` samples at `rate` make */
int port_voice_filter_frames(int count, int rate);
/* `count` mono samples at `rate`, as the SPU2 would play them: port_voice_filter_frames() stereo frames */
void port_voice_filter(const int16_t *samples, int count, int rate, int16_t *frames);
