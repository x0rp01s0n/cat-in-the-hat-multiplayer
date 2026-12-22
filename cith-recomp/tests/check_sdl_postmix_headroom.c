#include <SDL3/SDL.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

static atomic_int result;

static void SDLCALL capture(void *unused, const SDL_AudioSpec *spec, float *buffer, int len)
{
    (void)unused;
    (void)spec;
    for (int i = 0; i < len / (int)sizeof(*buffer); ++i) {
        if (buffer[i] > .01f || buffer[i] < -.01f) {
            int init = 0;
            int sample = (int)(buffer[i] * 1000.0f + (buffer[i] > 0 ? .5f : -.5f));
            atomic_compare_exchange_strong(&result, &init, sample);
            break;
        }
    }
}

static int fail(const char *action)
{
    fprintf(stderr, "%s: %s\n", action, SDL_GetError());
    return 3;
}

int main(int argc, char **argv)
{
    SDL_AudioStream *streams[3];
    SDL_AudioSpec wanted = { .format = SDL_AUDIO_F32, .channels = 2, .freq = 48000 };
    SDL_AudioDeviceID device;
    float pcm[4096];
    int observed, expected;

    if (argc != 3)
        return 2;
    expected = atoi(argv[1]);
    if (!SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy") || !SDL_Init(SDL_INIT_AUDIO))
        return fail("initialize dummy device");
    device = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &wanted);
    if (!device || !SDL_PauseAudioDevice(device) || !SDL_SetAudioPostmixCallback(device, capture, NULL))
        return fail("prepare device");
    for (int i = 0; i < 3; ++i) {
        streams[i] = SDL_CreateAudioStream(&wanted, &wanted);
        if (!streams[i])
            return fail("create voice");
        for (int j = 0; j < (int)SDL_arraysize(pcm); ++j)
            pcm[j] = i == 0 ? strtof(argv[2], NULL) : .8f;
        if (!SDL_BindAudioStream(device, streams[i]) || !SDL_PutAudioStreamData(streams[i], pcm, sizeof pcm))
            return fail("queue voice");
    }
    if (!SDL_ResumeAudioDevice(device))
        return fail("resume playback");
    for (int i = 0; i < 100 && !atomic_load(&result); ++i)
        SDL_Delay(10);
    observed = atomic_load(&result);
    printf("SDL %s, 3 voices: first postmix sample %.3f (want %.3f)\n",
           SDL_GetCurrentAudioDriver(), observed / 1000.0, expected / 1000.0);
    if (!SDL_PauseAudioDevice(device))
        return fail("pause playback");
    for (int i = 0; i < 3; ++i)
        SDL_DestroyAudioStream(streams[i]);
    SDL_CloseAudioDevice(device);
    SDL_Quit();
    return observed != expected;
}
