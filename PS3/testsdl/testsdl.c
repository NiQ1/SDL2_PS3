/*
  Minimal SDL2 smoke test for the PS3 port.

  Initializes video, audio, game controllers and timers, then for about ten
  seconds (or until START is pressed / the XMB asks to quit):
  - draws with the renderer (clear, filled and blended rects, lines, a texture
    copied plainly, with color modulation and rotated),
  - plays a quiet sine tone through the audio callback,
  - reports game controller buttons and rumbles on press,
  - runs a worker thread that signals the main thread through a mutex/condition.

  This software is provided 'as-is', without any express or implied warranty.
  Permission is granted to anyone to use this software for any purpose.
*/
#include "SDL.h"

extern void TestSatelliteLibraries(void); /* testlibs.c */

#include <math.h>

#define TONE_FREQUENCY 440.0
#define TEST_DURATION_MS 10000

static double tone_phase = 0.0;

static void SDLCALL AudioCallback(void *userdata, Uint8 *stream, int len)
{
    const SDL_AudioSpec *spec = (const SDL_AudioSpec *)userdata;
    float *samples = (float *)stream;
    const int frames = len / (int)(sizeof(float) * spec->channels);
    int i, c;

    for (i = 0; i < frames; ++i) {
        const float value = (float)(0.1 * sin(tone_phase));
        for (c = 0; c < spec->channels; ++c) {
            *samples++ = value;
        }
        tone_phase += 2.0 * M_PI * TONE_FREQUENCY / spec->freq;
        if (tone_phase > 2.0 * M_PI) {
            tone_phase -= 2.0 * M_PI;
        }
    }
}

typedef struct
{
    SDL_mutex *lock;
    SDL_cond *cond;
    int ticks;
    SDL_bool quit;
} WorkerData;

static int SDLCALL WorkerThread(void *userdata)
{
    WorkerData *data = (WorkerData *)userdata;

    for (;;) {
        SDL_Delay(100);
        SDL_LockMutex(data->lock);
        if (data->quit) {
            SDL_UnlockMutex(data->lock);
            break;
        }
        ++data->ticks;
        SDL_CondSignal(data->cond);
        SDL_UnlockMutex(data->lock);
    }
    return 0;
}

static SDL_Texture *CreateCheckerTexture(SDL_Renderer *renderer)
{
    SDL_Texture *texture;
    Uint32 pixels[64 * 64];
    int x, y;

    for (y = 0; y < 64; ++y) {
        for (x = 0; x < 64; ++x) {
            pixels[y * 64 + x] = (((x / 8) + (y / 8)) & 1) ? 0xFFFFFFFF : 0xFF2060C0;
        }
    }
    texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, 64, 64);
    if (texture) {
        SDL_UpdateTexture(texture, NULL, pixels, 64 * sizeof(Uint32));
    }
    return texture;
}

int main(int argc, char *argv[])
{
    SDL_Window *window;
    SDL_Renderer *renderer;
    SDL_Texture *texture;
    SDL_GameController *controller = NULL;
    SDL_AudioSpec want, have;
    SDL_AudioDeviceID audio;
    SDL_Thread *thread;
    WorkerData worker;
    SDL_RendererInfo info;
    Uint64 start;
    SDL_bool done = SDL_FALSE;
    int frame = 0;

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER | SDL_INIT_TIMER) < 0) {
        SDL_Log("SDL_Init failed: %s", SDL_GetError());
        return 1;
    }
    SDL_Log("SDL %d.%d.%d on %s", SDL_MAJOR_VERSION, SDL_MINOR_VERSION, SDL_PATCHLEVEL, SDL_GetPlatform());

    TestSatelliteLibraries();

    window = SDL_CreateWindow("testsdl", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1280, 720, 0);
    if (!window) {
        SDL_Log("SDL_CreateWindow failed: %s", SDL_GetError());
        return 1;
    }
    renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_PRESENTVSYNC);
    if (!renderer) {
        SDL_Log("SDL_CreateRenderer failed: %s", SDL_GetError());
        return 1;
    }
    SDL_GetRendererInfo(renderer, &info);
    SDL_Log("Renderer: %s", info.name);
    texture = CreateCheckerTexture(renderer);

    SDL_zero(want);
    want.freq = 48000;
    want.format = AUDIO_F32SYS;
    want.channels = 2;
    want.samples = 1024;
    want.callback = AudioCallback;
    want.userdata = &have;
    audio = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (audio) {
        SDL_PauseAudioDevice(audio, 0);
    } else {
        SDL_Log("SDL_OpenAudioDevice failed: %s", SDL_GetError());
    }

    SDL_zero(worker);
    worker.lock = SDL_CreateMutex();
    worker.cond = SDL_CreateCond();
    thread = SDL_CreateThread(WorkerThread, "worker", &worker);

    start = SDL_GetTicks64();
    while (!done && SDL_GetTicks64() - start < TEST_DURATION_MS) {
        SDL_Event event;
        SDL_Rect rect;
        SDL_Rect src;

        while (SDL_PollEvent(&event)) {
            switch (event.type) {
            case SDL_QUIT:
                done = SDL_TRUE;
                break;
            case SDL_CONTROLLERDEVICEADDED:
                if (!controller) {
                    controller = SDL_GameControllerOpen(event.cdevice.which);
                    SDL_Log("Opened %s", controller ? SDL_GameControllerName(controller) : SDL_GetError());
                }
                break;
            case SDL_CONTROLLERBUTTONDOWN:
                SDL_Log("Button %s", SDL_GameControllerGetStringForButton((SDL_GameControllerButton)event.cbutton.button));
                if (event.cbutton.button == SDL_CONTROLLER_BUTTON_START) {
                    done = SDL_TRUE;
                } else if (controller) {
                    SDL_GameControllerRumble(controller, 0xFFFF, 0xFFFF, 250);
                }
                break;
            default:
                break;
            }
        }

        SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);
        SDL_SetRenderDrawColor(renderer, 0x20, 0x20, 0x20, 0xFF);
        SDL_RenderClear(renderer);

        rect.x = 100 + (frame * 4) % 800;
        rect.y = 100;
        rect.w = 200;
        rect.h = 150;
        SDL_SetRenderDrawColor(renderer, 0xFF, 0x40, 0x40, 0xFF);
        SDL_RenderFillRect(renderer, &rect);

        SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(renderer, 0x40, 0xFF, 0x40, 0x80);
        rect.x += 100;
        rect.y += 75;
        SDL_RenderFillRect(renderer, &rect);

        SDL_SetRenderDrawColor(renderer, 0xFF, 0xFF, 0xFF, 0xFF);
        SDL_RenderDrawLine(renderer, 0, 0, 1279, 719);

        if (texture) {
            rect.x = 100;
            rect.y = 400;
            rect.w = 128;
            rect.h = 128;
            SDL_RenderCopy(renderer, texture, NULL, &rect); /* RSX transfer */

            src.x = 8;
            src.y = 8;
            src.w = 32;
            src.h = 32;
            rect.x = 300;
            SDL_SetTextureColorMod(texture, 0xFF, 0x80, 0x80);
            SDL_RenderCopy(renderer, texture, &src, &rect); /* CPU, modulated */
            SDL_SetTextureColorMod(texture, 0xFF, 0xFF, 0xFF);

            rect.x = 500;
            SDL_RenderCopyEx(renderer, texture, NULL, &rect, frame * 2.0, NULL, SDL_FLIP_NONE);
        }

        SDL_RenderPresent(renderer);
        ++frame;
    }

    SDL_LockMutex(worker.lock);
    SDL_CondWaitTimeout(worker.cond, worker.lock, 1000);
    worker.quit = SDL_TRUE;
    SDL_Log("Worker ticked %d times, %d frames rendered", worker.ticks, frame);
    SDL_UnlockMutex(worker.lock);
    SDL_WaitThread(thread, NULL);
    SDL_DestroyCond(worker.cond);
    SDL_DestroyMutex(worker.lock);

    if (audio) {
        SDL_CloseAudioDevice(audio);
    }
    if (controller) {
        SDL_GameControllerClose(controller);
    }
    if (texture) {
        SDL_DestroyTexture(texture);
    }
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
