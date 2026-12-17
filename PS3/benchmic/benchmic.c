/*
  benchmic: measures how much PPU time recording from the microphone takes.

  Two busy threads keep both of the PPU's hardware threads loaded and count
  how much work they get done. The drop while recording, compared with no
  microphone open, is what capturing costs, conversion included. SDL has to
  be built with SDL_AUDIO_DRIVER_PS3_MICROPHONE (build it with /p:SDLPS3Microphone=true).

  An optional argument sets the busy threads' priority (default 1500, SDL's
  low priority).

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely.
*/
#include "SDL.h"
#include <sys/ppu_thread.h>

#define PHASE_MS 6000
#define ROUNDS 3

static SDL_atomic_t stop;
static SDL_atomic_t frames;
static int busy_priority = 0; /* 0: SDL's low priority */

static int SDLCALL Busy(void *data)
{
    Uint64 *count = (Uint64 *)data;
    volatile Uint32 x = 1;

    /* Below the main and audio threads, so it only uses the time they don't */
    if (busy_priority) {
        sys_ppu_thread_t self;
        sys_ppu_thread_get_id(&self);
        sys_ppu_thread_set_priority(self, busy_priority);
    } else {
        SDL_SetThreadPriority(SDL_THREAD_PRIORITY_LOW);
    }
    while (!SDL_AtomicGet(&stop)) {
        int i;
        for (i = 0; i < 1000; ++i) {
            x = x * 1664525u + 1013904223u;
        }
        ++*count;
    }
    return 0;
}

static void SDLCALL Capture(void *userdata, Uint8 *stream, int len)
{
    static Uint8 sink[65536];
    (void)userdata;
    SDL_memcpy(sink, stream, SDL_min(len, (int)sizeof(sink)));
    SDL_AtomicAdd(&frames, len);
}

/* Returns the work the busy threads did, per second */
static double Measure(const SDL_AudioSpec *want, int *bytes_per_second)
{
    Uint64 counts[2] = { 0, 0 };
    SDL_Thread *threads[2];
    SDL_AudioDeviceID dev = 0;
    Uint32 start, elapsed;
    int i;

    if (want) {
        dev = SDL_OpenAudioDevice(NULL, 1, want, NULL, 0);
        if (!dev) {
            SDL_Log("BENCH couldn't open the microphone: %s", SDL_GetError());
            return 0;
        }
        SDL_PauseAudioDevice(dev, 0);
        SDL_Delay(1000); /* let it start */
    }
    SDL_AtomicSet(&frames, 0);
    SDL_AtomicSet(&stop, 0);
    start = SDL_GetTicks();
    for (i = 0; i < 2; ++i) {
        threads[i] = SDL_CreateThread(Busy, "busy", &counts[i]);
    }
    SDL_Delay(PHASE_MS);
    SDL_AtomicSet(&stop, 1);
    for (i = 0; i < 2; ++i) {
        SDL_WaitThread(threads[i], NULL);
    }
    elapsed = SDL_GetTicks() - start;
    *bytes_per_second = (int)((Sint64)SDL_AtomicGet(&frames) * 1000 / elapsed);
    if (dev) {
        SDL_CloseAudioDevice(dev);
    }
    return (double)(counts[0] + counts[1]) * 1000.0 / elapsed;
}

int main(int argc, char *argv[])
{
    static const struct {
        const char *name;
        int freq;
        SDL_AudioFormat format;
        int channels;
    } cases[] = {
        { "48000 Hz float mono (no conversion)", 48000, AUDIO_F32SYS, 1 },
        { "16000 Hz S16 mono (voice chat)", 16000, AUDIO_S16SYS, 1 },
        { "44100 Hz S16 stereo", 44100, AUDIO_S16SYS, 2 },
    };
    double base[ROUNDS], loaded[SDL_arraysize(cases)][ROUNDS];
    int round, c, bps;

    if (argc > 1) {
        busy_priority = SDL_atoi(argv[1]);
    }
    SDL_Log("BENCH busy threads at priority %d", busy_priority ? busy_priority : 1500);
    if (SDL_Init(SDL_INIT_AUDIO) < 0) {
        SDL_Log("BENCH SDL_Init failed: %s", SDL_GetError());
        return 1;
    }
    if (SDL_GetNumAudioDevices(1) == 0) {
        SDL_Log("BENCH no capture devices: was SDL built with SDL_AUDIO_DRIVER_PS3_MICROPHONE?");
        SDL_Quit();
        SDL_Log("BENCH exited cleanly");
        return 1;
    }
    for (round = 0; round < ROUNDS; ++round) {
        base[round] = Measure(NULL, &bps);
        SDL_Log("BENCH round %d no microphone: %.0f", round, base[round]);
        for (c = 0; c < (int)SDL_arraysize(cases); ++c) {
            SDL_AudioSpec want;
            SDL_zero(want);
            want.freq = cases[c].freq;
            want.format = cases[c].format;
            want.channels = cases[c].channels;
            want.samples = 1024;
            want.callback = Capture;
            loaded[c][round] = Measure(&want, &bps);
            SDL_Log("BENCH round %d %s: %.0f, %d bytes/s delivered", round, cases[c].name, loaded[c][round], bps);
        }
    }
    {
        double b = 0;
        for (round = 0; round < ROUNDS; ++round) {
            b += base[round] / ROUNDS;
        }
        SDL_Log("BENCH baseline spread: %.2f%% to %.2f%%",
                (base[0] / b - 1) * 100, (base[ROUNDS - 1] / b - 1) * 100);
        for (c = 0; c < (int)SDL_arraysize(cases); ++c) {
            double l = 0;
            for (round = 0; round < ROUNDS; ++round) {
                l += loaded[c][round] / ROUNDS;
            }
            SDL_Log("BENCH %s: %.2f%% of the PPU", cases[c].name, (1.0 - l / b) * 100);
        }
    }
    SDL_Quit();
    SDL_Log("BENCH exited cleanly");
    return 0;
}
