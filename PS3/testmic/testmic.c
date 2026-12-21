/*
  testmic: checks audio capture on the PS3 and the Xbox 360.

  After the user presses Cross (A on the Xbox 360) each time, it records
  3 seconds of quiet, then 5 seconds while the user speaks, and compares
  their levels; then it plays the recording back, and the user presses
  Cross or A if they heard it, or Circle or B if not. Last, it closes the
  microphone and opens it again.

  With "noprompt", it doesn't wait for the user, and skips the playback.

  SDL has to be built with SDL_AUDIO_DRIVER_PS3_MICROPHONE or
  SDL_AUDIO_DRIVER_XBOX360_MICROPHONE (build it with
  /p:SDLPS3Microphone=true or /p:SDLXbox360Microphone=true).

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely.
*/
#include "SDL.h"

#define RATE 48000
#define MAX_SECONDS 5

static int failures = 0;
static SDL_bool noprompt = SDL_FALSE;
static SDL_bool removed = SDL_FALSE;
static float recording[RATE * MAX_SECONDS];
static SDL_atomic_t recorded;   /* samples recorded */
static SDL_atomic_t played;     /* samples played back */
static float peak;              /* the loudest sample since it was reset */
static SDL_SpinLock peak_lock;

static void Check(SDL_bool ok, const char *what)
{
    SDL_Log("MIC %s %s", ok ? "ok    " : "FAILED", what);
    if (!ok) {
        ++failures;
    }
}

static void SDLCALL Capture(void *userdata, Uint8 *stream, int len)
{
    const float *samples = (const float *)stream;
    const int count = len / (int)sizeof(float);
    int i, at = SDL_AtomicGet(&recorded);

    (void)userdata;
    SDL_AtomicLock(&peak_lock);
    for (i = 0; i < count; ++i) {
        const float v = SDL_fabsf(samples[i]);
        if (v > peak) {
            peak = v;
        }
        if (at < (int)SDL_arraysize(recording)) {
            recording[at++] = samples[i];
        }
    }
    SDL_AtomicUnlock(&peak_lock);
    SDL_AtomicSet(&recorded, at);
}

static void SDLCALL Playback(void *userdata, Uint8 *stream, int len)
{
    float *samples = (float *)stream;
    const int count = len / (int)sizeof(float);
    const int total = *(int *)userdata;
    int i, at = SDL_AtomicGet(&played);

    for (i = 0; i < count; ++i) {
        samples[i] = (at < total) ? recording[at++] : 0.0f;
    }
    SDL_AtomicSet(&played, at);
}

static SDL_GameController *pad = NULL;

/* Waits for Cross (1) or Circle (2), drawing the screen */
static int WaitButton(SDL_Renderer *renderer, Uint8 r, Uint8 g, Uint8 b)
{
    if (noprompt) {
        return 1;
    }
    for (;;) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_CONTROLLERDEVICEADDED && !pad) {
                pad = SDL_GameControllerOpen(event.cdevice.which);
            } else if (event.type == SDL_CONTROLLERBUTTONDOWN) {
                if (event.cbutton.button == SDL_CONTROLLER_BUTTON_A) {
                    return 1;
                } else if (event.cbutton.button == SDL_CONTROLLER_BUTTON_B) {
                    return 2;
                }
            } else if (event.type == SDL_QUIT) {
                return 0;
            }
        }
        SDL_SetRenderDrawColor(renderer, r, g, b, 255);
        SDL_RenderClear(renderer);
        SDL_RenderPresent(renderer);
    }
}

static float Peak(void)
{
    float v;
    SDL_AtomicLock(&peak_lock);
    v = peak;
    peak = 0.0f;
    SDL_AtomicUnlock(&peak_lock);
    return v;
}

static void Draw(SDL_Renderer *renderer, Uint8 r, Uint8 g, Uint8 b)
{
    float level;
    SDL_Rect bar;

    SDL_AtomicLock(&peak_lock);
    level = peak;
    SDL_AtomicUnlock(&peak_lock);
    SDL_SetRenderDrawColor(renderer, r, g, b, 255);
    SDL_RenderClear(renderer);
    bar.x = 100;
    bar.y = 300;
    bar.w = (int)(SDL_min(level, 1.0f) * 1080);
    bar.h = 120;
    SDL_SetRenderDrawColor(renderer, 255, 255, 255, 255);
    SDL_RenderFillRect(renderer, &bar);
    SDL_RenderPresent(renderer);
}

/* Records for the given time, drawing the level, and returns the peak */
static float Record(SDL_AudioDeviceID dev, SDL_Renderer *renderer, Uint32 ms, Uint8 r, Uint8 g, Uint8 b)
{
    const Uint32 end = SDL_GetTicks() + ms;
    float loudest = 0.0f, level;
    SDL_Event event;

    Peak();
    SDL_AtomicSet(&recorded, 0);
    SDL_PauseAudioDevice(dev, 0);
    while (!SDL_TICKS_PASSED(SDL_GetTicks(), end)) {
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_AUDIODEVICEREMOVED && event.adevice.iscapture) {
                SDL_Log("MIC the microphone was removed");
                removed = SDL_TRUE;
            }
        }
        Draw(renderer, r, g, b);
        level = Peak(); /* not in SDL_max(), which would call it twice */
        loudest = SDL_max(loudest, level);
    }
    SDL_PauseAudioDevice(dev, 1);
    return loudest;
}

static SDL_AudioDeviceID OpenMic(SDL_AudioSpec *have)
{
    SDL_AudioSpec want;
    SDL_AudioDeviceID dev;

    SDL_zero(want);
    want.freq = RATE;
    want.format = AUDIO_F32SYS;
    want.channels = 1;
    want.samples = 1024;
    want.callback = Capture;
    dev = SDL_OpenAudioDevice(NULL, 1, &want, have, 0);
    if (!dev) {
        SDL_Log("MIC couldn't open the microphone: %s", SDL_GetError());
    }
    return dev;
}

int main(int argc, char *argv[])
{
    SDL_Window *window;
    SDL_Renderer *renderer;
    SDL_AudioSpec have, want;
    SDL_AudioDeviceID mic, out;
    float quiet, speech;
    int count, total, answer = 0, i;
    Uint32 start;

    for (i = 1; i < argc; ++i) {
        if (SDL_strcmp(argv[i], "noprompt") == 0) {
            noprompt = SDL_TRUE;
        }
    }
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER) < 0) {
        SDL_Log("MIC SDL_Init failed: %s", SDL_GetError());
        return 1;
    }
    window = SDL_CreateWindow("testmic", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1280, 720, 0);
    renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_PRESENTVSYNC);

    count = SDL_GetNumAudioDevices(1);
    if (count == 0) {
        SDL_Log("MIC no capture devices: was SDL built with microphone support?");
    }
    SDL_Log("MIC %d capture devices: %s", count, count > 0 ? SDL_GetAudioDeviceName(0, 1) : "");
    Check(count == 1, "one capture device");

    mic = OpenMic(&have);
    Check(mic != 0, "open the microphone");
    if (!mic) {
        goto done;
    }

    SDL_Log("MIC format 0x%x, %d channels, %d Hz", have.format, have.channels, have.freq);

    SDL_Log("MIC press Cross, then stay quiet for 3 seconds (gray, then dark blue)");
    WaitButton(renderer, 60, 60, 60);
    quiet = Record(mic, renderer, 3000, 20, 20, 90);
    SDL_Log("MIC press Cross, then talk for 5 seconds (gray, then green)");
    WaitButton(renderer, 60, 60, 60);
    speech = Record(mic, renderer, 5000, 20, 120, 40);
    total = SDL_AtomicGet(&recorded);
    SDL_Log("MIC quiet peak %g, speech peak %g, %d samples in 5 s", quiet, speech, total);
    Check(!removed, "the microphone stayed connected");
    Check(total > RATE * 9 / 2 && total <= RATE * 5, "about 5 seconds recorded");
    if (noprompt) {
        goto reopen;
    }
    Check(speech > 0.05f && speech > quiet * 3.0f, "speech is louder than quiet");

    /* Play it back */
    SDL_zero(want);
    want.freq = RATE;
    want.format = AUDIO_F32SYS;
    want.channels = 1;
    want.samples = 1024;
    want.callback = Playback;
    want.userdata = &total;
    SDL_AtomicSet(&played, 0);
    out = SDL_OpenAudioDevice(NULL, 0, &want, NULL, 0);
    Check(out != 0, "open the output");
    SDL_Log("MIC playing it back: press Cross if you hear it, Circle if not (purple)");
    if (out) {
        SDL_PauseAudioDevice(out, 0);
    }
    start = SDL_GetTicks();
    while (!answer && !SDL_TICKS_PASSED(SDL_GetTicks(), start + 10 * 60 * 1000)) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_CONTROLLERDEVICEADDED && !pad) {
                pad = SDL_GameControllerOpen(event.cdevice.which);
            } else if (event.type == SDL_CONTROLLERBUTTONDOWN) {
                if (event.cbutton.button == SDL_CONTROLLER_BUTTON_A) {
                    answer = 1;
                } else if (event.cbutton.button == SDL_CONTROLLER_BUTTON_B) {
                    answer = 2;
                }
            }
        }
        /* Repeat it until there's an answer */
        if (SDL_AtomicGet(&played) >= total + RATE) {
            SDL_AtomicSet(&played, 0);
        }
        Draw(renderer, 90, 30, 110);
    }
    Check(answer == 1, "the recording was heard");
    if (out) {
        SDL_CloseAudioDevice(out);
    }

reopen:
    /* Close and open it again */
    SDL_CloseAudioDevice(mic);
    mic = OpenMic(&have);
    Check(mic != 0, "open the microphone again");
    if (mic) {
        SDL_AtomicSet(&recorded, 0);
        SDL_PauseAudioDevice(mic, 0);
        /* It takes a moment to start */
        start = SDL_GetTicks();
        while (SDL_AtomicGet(&recorded) < RATE && !SDL_TICKS_PASSED(SDL_GetTicks(), start + 3000)) {
            Draw(renderer, 20, 20, 90);
        }
        SDL_Log("MIC %d samples %u ms after opening it again", SDL_AtomicGet(&recorded), SDL_GetTicks() - start);
        Check(SDL_AtomicGet(&recorded) >= RATE, "it records again");
        SDL_CloseAudioDevice(mic);
    }

done:
    SDL_Log("MIC %d failures", failures);
    SDL_Log("MIC done");
    SDL_Quit();
    SDL_Log("MIC exited cleanly");
    return 0;
}
