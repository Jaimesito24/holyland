/* The voices' PS2 sound (port/audio/voice_filter.c): speech keeps its loudness and its words' shape, gets a little noise
   and no more, silence stays silent, and the loudest input never wraps round.

     voice_filter_test */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "port/settings.h"
#include "voice_filter.h"

#define SECONDS 2
#define TURN 6.283185307179586

static int failed, checked;

static void check(const char *what, int filter, double got, double low, double high) {
    const int ok = got >= low && got <= high;

    checked++;
    failed += !ok;
    printf("%s filter %d: %s: %.2f (%.2f to %.2f)\n", ok ? "ok  " : "FAIL", filter, what, got, low, high);
}

/* The tone's level in the left side's second half, and what is left without it (both as amplitudes) */
static double tone_level(const int16_t *frames, int count, double hz, double *rest) {
    const int from = count / 2;
    double c = 0, s = 0, power = 0, tone;
    int i;

    for (i = from; i < count; i++) {
        const double x = frames[i * 2], a = TURN * hz * i / 48000;

        c += x * cos(a);
        s += x * sin(a);
        power += x * x;
    }
    tone = 2 * sqrt(c * c + s * s) / (count - from);
    power = 2 * power / (count - from) - tone * tone;
    *rest = power > 0 ? sqrt(power) : 0;
    return tone;
}

static void one(int filter) {
    const int rate = port_voice_filter_rate(filter), count = rate * SECONDS;
    const int frames = port_voice_filter_frames(count, rate);
    int16_t *in = calloc((size_t)count, 2), *out = calloc((size_t)frames, 4);
    double level, rest, loudest = 0;
    int i, wrapped = 0, sides = 0;

    check("seconds", filter, frames / 48000.0, SECONDS * 0.999, SECONDS * 1.001);
    port_voice_filter(in, count, rate, out);
    for (i = 0; i < frames * 2; i++) {
        loudest = fmax(loudest, abs(out[i]));
    }
    check("silence", filter, loudest, 0, 0);

    for (i = 0; i < count; i++) { /* (as loud as the voices are: about -21 dB) */
        in[i] = (int16_t)(4000 * sin(TURN * 500 * i / rate));
    }
    port_voice_filter(in, count, rate, out);
    /* (the SPU2's pitch is a whole number of 4096ths, so the tone comes out a hair off) */
    level = tone_level(out, frames, 500 * ((rate * 4096 + 24000) / 48000) / (rate * 4096 / 48000.0), &rest);
    check("a tone's loudness, dB", filter, 20 * log10(level / 4000), -1.5, 1.5);
    check("its noise, dB below it", filter, 20 * log10(level / rest), 20, 60);
    for (i = 0; i < frames; i++) {
        sides += out[i * 2] != out[i * 2 + 1];
    }
    check("both sides alike", filter, sides, 0, 0);

    for (i = 0; i < count; i++) {
        in[i] = i / (rate / 200) % 2 ? 32767 : -32768;
    }
    port_voice_filter(in, count, rate, out);
    for (i = 48; i < frames; i++) { /* (a wrap: from one end to the other within a sample) */
        wrapped += abs(out[i * 2] - out[i * 2 - 2]) > 50000;
    }
    check("the loudest square wave wraps", filter, wrapped, 0, 0);
    free(in);
    free(out);
}

int main(void) {
    int filter;

    check("Off has no rate", PORT_VOICE_FILTER_OFF, port_voice_filter_rate(PORT_VOICE_FILTER_OFF), 0, 0);
    for (filter = PORT_VOICE_FILTER_SOFT; filter < PORT_VOICE_FILTER_COUNT; filter++) {
        one(filter);
    }
    printf("%d checks, %d failed\n", checked, failed);
    return failed != 0;
}
