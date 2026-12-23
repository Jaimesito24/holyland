/* Voices for the game's conversations, which have none of their own: a recording for each page of a message box
   (Message_OpenBox and Message_Update, src/game/ui/message.c, via port/host.h), played as the page opens.

   The recordings are the player's files, in <data folder>/voices/: 3403.wav for message 3403's first page, 3403-2.wav
   for its second, any WAV SDL reads. A page with none is silent, as in the game. They are mixed into the sound where
   the SPU2's frames go out (output.c), so the player's volume holds for them, and --audio-dump has them.

   As with mods, a scripted run (--headless or --input) has none, so that its sound is the game's own, unless
   KF4_VOICES names a folder or KF4_READ_SETTINGS is set. KF4_VOICES=none: none in any run. Only where the disc plays
   English: the recordings speak that text.

   The player's Voice Filter (voice_filter.c) makes them sound as the PS2's own sounds do. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "port/audio.h"
#include "port/disc_release.h"
#include "port/host.h"
#include "port/platform.h"
#include "port/settings.h"
#include "voice_filter.h"

#ifdef KF4_HAVE_SDL
#include <SDL3/SDL.h>

#define VOICE_RATE 48000    /* (the SPU2's) */
#define FADE_FRAMES 3600    /* 75 ms: a voice cut short by the next page or the box closing */

typedef struct {
    int16_t *frames; /* stereo (SDL's memory; NULL: no voice) */
    int count, at;
    int fade;        /* frames left of its fade, 0: not fading */
} Voice;

/* the page's voice, and the one before it as it fades (under port_audio_lock: the audio thread mixes them) */
static Voice speaking, leaving;
static volatile int32_t voice_gain = 0x10000; /* the player's Voice Volume: 0x10000 is the recording as made */
static volatile int voice_filter = PORT_VOICE_FILTER_PS2;
static int message, page;                     /* what the box shows (the game's thread) */

/* The folder the recordings are in, NULL when this run has none */
static const char *voices_folder(void) {
    static char folder[2048];
    static int known;

    if (!known) {
        const char *asked = getenv("KF4_VOICES");

        known = 1;
        if (asked != NULL) {
            snprintf(folder, sizeof(folder), "%s", strcmp(asked, "none") != 0 ? asked : "");
        } else if ((!port_options.headless && port_options.input == NULL) || getenv("KF4_READ_SETTINGS") != NULL) {
            snprintf(folder, sizeof(folder), "%s/voices", port_data_dir());
        }
        if (folder[0] != '\0' && port_disc_info()->language != DISC_LANGUAGE_ENGLISH) {
            folder[0] = '\0';
        }
    }
    return folder[0] != '\0' ? folder : NULL;
}

/* The recording's samples through the filter, as 48 kHz stereo; no frames when there is no memory */
static Voice filtered(const int16_t *samples, int count, int rate) {
    Voice voice = {0};

    voice.count = port_voice_filter_frames(count, rate);
    voice.frames = SDL_malloc((size_t)voice.count * 4 + 4);
    if (voice.frames != NULL) {
        port_voice_filter(samples, count, rate, voice.frames);
    }
    return voice;
}

/* The page's recording as 48 kHz stereo; no frames when there is none */
static Voice load_voice(void) {
    const int rate = port_voice_filter_rate(voice_filter);
    const SDL_AudioSpec wanted = {SDL_AUDIO_S16LE, rate != 0 ? 1 : 2, rate != 0 ? rate : VOICE_RATE};
    const char *folder = voices_folder();
    Voice voice = {0};
    SDL_AudioSpec spec;
    char path[2100];
    uint8_t *data = NULL, *frames = NULL;
    uint32_t size = 0;
    int bytes = 0;

    if (folder == NULL) {
        return voice;
    }
    if (page == 1) {
        snprintf(path, sizeof(path), "%s/%d.wav", folder, message);
    } else {
        snprintf(path, sizeof(path), "%s/%d-%d.wav", folder, message, page);
    }
    if (!SDL_GetPathInfo(path, NULL)) {
        return voice;
    }
    if (!SDL_LoadWAV(path, &spec, &data, &size) ||
        !SDL_ConvertAudioSamples(&spec, data, (int)size, &wanted, &frames, &bytes)) {
        fprintf(stderr, "[voices] %s cannot be played: %s\n", path, SDL_GetError());
    } else {
        if (rate != 0) {
            voice = filtered((const int16_t *)frames, bytes / 2, rate);
            SDL_free(frames);
        } else {
            voice.frames = (int16_t *)frames;
            voice.count = bytes / 4;
        }
        fprintf(stderr, "[voices] message %d, page %d: %.1f s\n", message, page, (double)voice.count / VOICE_RATE);
    }
    SDL_free(data);
    return voice;
}

/* The voice speaking fades out, and `next` (maybe none) begins */
static void change_voice(Voice next) {
    int16_t *done;

    port_audio_lock();
    done = leaving.frames;
    leaving = speaking;
    leaving.fade = FADE_FRAMES;
    speaking = next;
    port_audio_unlock();
    SDL_free(done);
}

void port_voice_open(int message_id) {
    message = message_id;
    page = 1;
    change_voice(load_voice());
}

void port_voice_next_page(void) {
    page++;
    change_voice(load_voice());
}

void port_voice_close(void) {
    if (speaking.frames != NULL) { /* (only the game's thread changes it) */
        change_voice((Voice){0});
    }
}

static void mix(Voice *voice, int16_t *frames, int count) {
    const int32_t gain = voice_gain;
    int i, side;

    for (i = 0; i < count && voice->at < voice->count; i++, voice->at++) {
        int32_t level = gain;

        if (voice->fade > 0) {
            level = (int32_t)((int64_t)gain * --voice->fade / FADE_FRAMES);
            if (voice->fade == 0) {
                voice->at = voice->count;
                return;
            }
        }
        for (side = 0; side < 2; side++) {
            int32_t sum = frames[i * 2 + side] + (int32_t)(((int64_t)voice->frames[voice->at * 2 + side] * level) >> 16);

            frames[i * 2 + side] = (int16_t)(sum > 32767 ? 32767 : sum < -32768 ? -32768 : sum);
        }
    }
}

void port_voice_mix(int16_t *frames, int count) {
    if (leaving.frames != NULL) {
        mix(&leaving, frames, count);
    }
    if (speaking.frames != NULL) {
        mix(&speaking, frames, count);
    }
}

void port_voice_set_volume(float gain) {
    voice_gain = gain <= 0.0f ? 0 : gain >= 1.0f ? 0x10000 : (int32_t)(gain * 65536.0f + 0.5f);
}

void port_voice_set_filter(int filter) {
    voice_filter = filter;
}

#else /* (built without SDL: no sound at all) */
void port_voice_open(int message_id) {
    (void)message_id;
}
void port_voice_next_page(void) {
}
void port_voice_close(void) {
}
void port_voice_mix(int16_t *frames, int count) {
    (void)frames, (void)count;
}
void port_voice_set_volume(float gain) {
    (void)gain;
}
void port_voice_set_filter(int filter) {
    (void)filter;
}
#endif
