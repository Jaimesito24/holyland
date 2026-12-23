/* A recording for a conversation (voices.c) made to sound like one of the PS2's: a clean studio voice, with its deep
   bass and crisp highs, stands out over the game's own sounds. It goes the way theirs do: a low sample rate,
   4 bits a sample in the SPU2's ADPCM, decoded and interpolated by the software SPU2's own code and table
   (third_party/ico-audio). The files stay as they are: the filter is the player's setting. */
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

#include "adpcm.h"
#include "spu2_internal.h" /* spu2_gauss */

#include "port/settings.h"
#include "voice_filter.h"

#define OUT_RATE 48000 /* (the SPU2's) */
#define PITCH_ONE 4096 /* the SPU2's pitch for a sound at 48 kHz */
#define LOW_CUT_HZ 130.0f /* (twice over: the boom of a close microphone, which the game's sounds have none of) */
#define DRIVE 2.0f        /* how hard the loud parts are pressed: mastered for a television */
#define LEVEL 1.2f        /* gives back the loudness the above takes */

int port_voice_filter_rate(int filter) {
    switch (filter) {
    case PORT_VOICE_FILTER_SOFT:
        return 22050;
    case PORT_VOICE_FILTER_PS2:
        return 16000;
    case PORT_VOICE_FILTER_ROUGH:
        return 11025;
    default:
        return 0;
    }
}

static int pitch_of(int rate) {
    return (rate * PITCH_ONE + OUT_RATE / 2) / OUT_RATE;
}

int port_voice_filter_frames(int count, int rate) {
    return (int)((int64_t)count * PITCH_ONE / pitch_of(rate));
}

static int clamp(int value, int low, int high) {
    return value < low ? low : value > high ? high : value;
}

/* The largest miss of this filter's guesses, from the samples themselves */
static int largest_miss(const int16_t *in, int filter, const adpcm_hist *before) {
    int32_t old = before->hist[0], older = before->hist[1];
    int f0, f1, i, most = 0;

    adpcm_filter(filter, &f0, &f1);
    for (i = 0; i < ADPCM_BLOCK_SAMPLES; i++) {
        const int miss = in[i] - ((old * f0 + older * f1 + 32) >> 6);

        most = miss > most ? miss : -miss > most ? -miss : most;
        older = old;
        old = in[i];
    }
    return most;
}

/* The block with this filter and shift, each sample's error carried to the next as the decoder will */
static void encode(const int16_t *in, int filter, int shift, const adpcm_hist *before, uint8_t *block) {
    const int step = 4096 >> shift;
    int32_t old = before->hist[0], older = before->hist[1];
    int f0, f1, i;

    adpcm_filter(filter, &f0, &f1);
    memset(block, 0, ADPCM_BLOCK_BYTES);
    block[0] = (uint8_t)(filter << 4 | shift);
    for (i = 0; i < ADPCM_BLOCK_SAMPLES; i++) {
        const int guess = (old * f0 + older * f1 + 32) >> 6, miss = in[i] - guess;
        const int nibble = clamp((miss + (miss < 0 ? -step : step) / 2) / step, -8, 7);

        block[2 + i / 2] |= (uint8_t)((nibble & 15) << (i % 2 * 4));
        older = old;
        old = clamp(nibble * step + guess, -32768, 32767);
    }
}

/* 28 samples through the SPU2's ADPCM and back: the filter that guesses best, the finest steps that reach its misses */
static void through_adpcm(int16_t *samples, adpcm_hist *hist) {
    uint8_t block[ADPCM_BLOCK_BYTES];
    int filter, best = 0, least = INT_MAX, shift = 12;

    for (filter = 0; filter < 5; filter++) {
        const int miss = largest_miss(samples, filter, hist);

        if (miss < least) {
            least = miss;
            best = filter;
        }
    }
    while (shift > 0 && 7 * (4096 >> shift) < least) {
        shift--;
    }
    encode(samples, best, shift, hist, block);
    adpcm_decode_block(block, samples, hist);
}

void port_voice_filter(const int16_t *samples, int count, int rate, int16_t *frames) {
    const int pitch = pitch_of(rate), total = port_voice_filter_frames(count, rate);
    const float follow = 1.0f - expf(-6.2831853f * LOW_CUT_HZ / (float)rate);
    int16_t block[ADPCM_BLOCK_SAMPLES] = {0}, last[4] = {0}; /* the interpolator's four, the oldest first */
    adpcm_hist hist = {{0, 0}};
    float low = 0.0f, lower = 0.0f;
    int read = 0, at = ADPCM_BLOCK_SAMPLES, frame, i;
    uint32_t counter = PITCH_ONE;

    for (frame = 0; frame < total; frame++) {
        int32_t out;

        for (; counter >= PITCH_ONE; counter -= PITCH_ONE) {
            if (at == ADPCM_BLOCK_SAMPLES) {
                for (i = 0; i < ADPCM_BLOCK_SAMPLES; i++) {
                    float in = read < count ? (float)samples[read++] / 32768.0f : 0.0f;

                    low += follow * (in - low);
                    in -= low;
                    lower += follow * (in - lower);
                    in -= lower;
                    block[i] = (int16_t)(tanhf(in * DRIVE) / DRIVE * LEVEL * 32767.0f);
                }
                through_adpcm(block, &hist);
                at = 0;
            }
            memmove(last, last + 1, 3 * sizeof(last[0]));
            last[3] = block[at++];
        }
        i = (int)(counter >> 4);
        out = (spu2_gauss[0x0FF - i] * last[0]) >> 15;
        out += (spu2_gauss[0x1FF - i] * last[1]) >> 15;
        out += (spu2_gauss[0x100 + i] * last[2]) >> 15;
        out += (spu2_gauss[i] * last[3]) >> 15;
        frames[frame * 2] = frames[frame * 2 + 1] = (int16_t)clamp(out, -32768, 32767);
        counter += (uint32_t)pitch;
    }
}
