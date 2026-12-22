#include "audio_output.h"

#include <SDL3/SDL.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

int recomp_verbose_logging(void) { return 0; }

int main(void)
{
    enum { RATE = 44100, DUR = RATE / 10, SLOT = 5, TARGET = 100 };
    int16_t pcm[DUR];
    RecompAudioMix mix = {0};
    SDL_AudioSpec spec;
    Uint8 *bytes;
    Uint32 size;
    unsigned first = 0, second = 0, spatial = 0;
    Uint32 left_start = 0, right_start = 0;
    const char *path = getenv("RECOMP_AUDIO_CAPTURE");

    if (!path) {
        fprintf(stderr, "Set RECOMP_AUDIO_CAPTURE to a fresh WAV path.\n");
        return 2;
    }

    for (unsigned i = 0; i < DUR; ++i)
        pcm[i] = 4096;
    mix.levels[0][RECOMP_SPEAKER_FRONT_LEFT] = 1.0f;
    mix.levels[0][RECOMP_SPEAKER_FRONT_RIGHT] = 1.0f;
    mix.ratio = 1.0f;

    /* The hardware limit is simultaneous mix-ins, not total creations. */
    for (uint32_t key = 1; key <= 64; ++key) {
        recomp_audio_output_set_submix(key, 1, &mix, 0);
        recomp_audio_output_remove_submix(key);
    }

    recomp_audio_output_set_submix(TARGET, 1, &mix, -1204);
    recomp_audio_output_route(SLOT, TARGET);
    for (unsigned i = 0;; ++i) {
        if (recomp_audio_output_submit(SLOT, (const uint8_t *)pcm, sizeof pcm, RATE, 1, 16, 0))
            break;
        if (i == 100) {
            fprintf(stderr, "SDL audio device did not open.\n");
            return 2;
        }
        SDL_Delay(10);
    }

    /* Reuse the same guest address at a different gain. The queued PCM
     * still belongs to the old route and must not be reset or amplified. */
    recomp_audio_output_remove_submix(TARGET);
    recomp_audio_output_set_submix(TARGET, 1, &mix, -602);
    recomp_audio_output_route(SLOT, TARGET);
    int submitted = recomp_audio_output_submit(SLOT, (const uint8_t *)pcm, sizeof pcm, RATE, 1, 16, 0);
    SDL_Delay(300);

    /* A mono input uses the submix's per-ear taps and delay, not two copies
     * of the dry signal. Leave enough silence to distinguish the onset. */
    mix.xtlk[0][RECOMP_SPEAKER_FRONT_LEFT] = 1.0f;
    mix.xtlk[0][RECOMP_SPEAKER_FRONT_RIGHT] = 1.0f;
    mix.hrir = (RecompAudioHrir){.taps = {{0.375f}, {0.625f}}, .delay = 12.0f, .enabled = 1};
    recomp_audio_output_set_submix(TARGET, 1, &mix, 0);
    for (unsigned i = 0; i < DUR / 8; ++i)
        pcm[i] = 0;
    submitted &= recomp_audio_output_submit(SLOT, (const uint8_t *)pcm, sizeof pcm, RATE, 1, 16, 0);
    SDL_Delay(200);
    recomp_audio_output_shutdown();

    if (!submitted || !SDL_LoadWAV(path, &spec, &bytes, &size) ||
        spec.format != SDL_AUDIO_F32 || spec.channels != 2) {
        fprintf(stderr, "No stereo float capture: %s\n", SDL_GetError());
        return 2;
    }
    const float *samples = (const float *)bytes;
    for (Uint32 i = 0; i < size / sizeof(*samples); i += 2) {
        if (fabsf(samples[i] - 0.03125f) < 0.001f)
            first++;
        if (fabsf(samples[i] - 0.06250f) < 0.001f)
            second++;
        if (!right_start && fabsf(samples[i + 1] - 0.078125f) < 0.004f)
            right_start = i / 2;
        if (right_start && !left_start && fabsf(samples[i] - 0.046875f) < 0.004f)
            left_start = i / 2;
        if (fabsf(samples[i] - 0.046875f) < 0.001f &&
            fabsf(samples[i + 1] - 0.078125f) < 0.001f)
            spatial++;
    }
    SDL_free(bytes);
    printf("Frames at old/new routed gains: %u/%u; spatial: %u (%u/%u onset)\n",
           first, second, spatial, left_start, right_start);
    return first < 3000 || second < 3000 || spatial < 3000 ||
           !right_start || left_start <= right_start + 5 || left_start > right_start + 20;
}
