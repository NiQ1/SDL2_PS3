/*
  Copyright (C) 1997-2025 Sam Lantinga <slouken@libsdl.org>

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely.
*/

/* Smoke test for the Xbox 360 port: exercises video, the render driver
   (including render targets, geometry, YUV textures and reading pixels),
   audio, threads, timers and game controllers. Press START + BACK on a
   controller to quit, or it exits by itself after 60 seconds. Output goes
   to the debugger through SDL_Log(). */

#include "SDL.h"

extern void TestSatelliteLibraries(void); /* testlibs.c */

#define TEST_SECONDS 60

typedef struct
{
    SDL_mutex *lock;
    SDL_cond *cond;
    int counter;
    SDL_bool done;
} ThreadData;

static float tone_phase = 0.0f;

static void SDLCALL AudioCallback(void *userdata, Uint8 *stream, int len)
{
    const SDL_AudioSpec *spec = (const SDL_AudioSpec *)userdata;
    Sint16 *samples = (Sint16 *)stream;
    int frames = len / (int)(sizeof(Sint16) * spec->channels);
    int i, c;

    for (i = 0; i < frames; ++i) {
        const Sint16 value = (Sint16)(SDL_sinf(tone_phase) * 3000.0f);
        for (c = 0; c < spec->channels; ++c) {
            *samples++ = value;
        }
        tone_phase += 2.0f * 3.14159265f * 440.0f / spec->freq;
        if (tone_phase > 2.0f * 3.14159265f) {
            tone_phase -= 2.0f * 3.14159265f;
        }
    }
}

static int SDLCALL CounterThread(void *ptr)
{
    ThreadData *data = (ThreadData *)ptr;

    SDL_LockMutex(data->lock);
    while (!data->done) {
        data->counter++;
        SDL_CondWaitTimeout(data->cond, data->lock, 100);
    }
    SDL_UnlockMutex(data->lock);
    return data->counter;
}

static SDL_Texture *CreateCheckerboard(SDL_Renderer *renderer)
{
    SDL_Texture *texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, 64, 64);
    void *pixels;
    int pitch, x, y;

    if (!texture) {
        SDL_Log("SDL_CreateTexture(streaming) failed: %s", SDL_GetError());
        return NULL;
    }
    if (SDL_LockTexture(texture, NULL, &pixels, &pitch) == 0) {
        for (y = 0; y < 64; ++y) {
            Uint32 *row = (Uint32 *)((Uint8 *)pixels + y * pitch);
            for (x = 0; x < 64; ++x) {
                row[x] = (((x / 8) + (y / 8)) & 1) ? 0xFFFFFFFF : 0xFF2060C0;
            }
        }
        SDL_UnlockTexture(texture);
    } else {
        SDL_Log("SDL_LockTexture failed: %s", SDL_GetError());
    }
    return texture;
}

static SDL_Texture *CreateYUVTexture(SDL_Renderer *renderer)
{
    SDL_Texture *texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_IYUV, SDL_TEXTUREACCESS_STREAMING, 64, 64);
    Uint8 y_plane[64 * 64], u_plane[32 * 32], v_plane[32 * 32];
    int i;

    if (!texture) {
        SDL_Log("SDL_CreateTexture(IYUV) failed: %s", SDL_GetError());
        return NULL;
    }
    for (i = 0; i < 64 * 64; ++i) {
        y_plane[i] = (Uint8)(i % 64 * 4);
    }
    SDL_memset(u_plane, 64, sizeof(u_plane));
    SDL_memset(v_plane, 192, sizeof(v_plane));
    if (SDL_UpdateYUVTexture(texture, NULL, y_plane, 64, u_plane, 32, v_plane, 32) < 0) {
        SDL_Log("SDL_UpdateYUVTexture failed: %s", SDL_GetError());
    }
    return texture;
}

static void DrawFrame(SDL_Renderer *renderer, SDL_Texture *checker, SDL_Texture *target, SDL_Texture *yuv, Uint32 ticks)
{
    SDL_Rect rect;
    SDL_Vertex verts[3];
    int w, h;

    SDL_GetRendererOutputSize(renderer, &w, &h);

    /* Draw into the target texture */
    SDL_SetRenderTarget(renderer, target);
    SDL_SetRenderDrawColor(renderer, 40, 0, 0, 255);
    SDL_RenderClear(renderer);
    SDL_SetRenderDrawColor(renderer, 255, 255, 0, 255);
    SDL_RenderDrawLine(renderer, 0, 0, 127, 127);
    SDL_RenderDrawLine(renderer, 127, 0, 0, 127);
    SDL_SetRenderTarget(renderer, NULL);

    SDL_SetRenderDrawColor(renderer, 16, 16, 32, 255);
    SDL_RenderClear(renderer);

    /* Moving filled rectangle with blending */
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer, 0, 255, 0, 128);
    rect.x = (int)(ticks / 5 % (Uint32)(w - 100));
    rect.y = h / 4;
    rect.w = 100;
    rect.h = 100;
    SDL_RenderFillRect(renderer, &rect);

    /* Textures */
    rect.x = 100;
    rect.y = h / 2;
    rect.w = 128;
    rect.h = 128;
    SDL_RenderCopy(renderer, checker, NULL, &rect);
    rect.x += 160;
    SDL_RenderCopyEx(renderer, target, NULL, &rect, (double)(ticks / 10 % 360), NULL, SDL_FLIP_NONE);
    rect.x += 160;
    if (yuv) {
        SDL_RenderCopy(renderer, yuv, NULL, &rect);
    }

    /* Geometry */
    verts[0].position.x = (float)w - 200.0f;
    verts[0].position.y = 100.0f;
    verts[1].position.x = (float)w - 100.0f;
    verts[1].position.y = 300.0f;
    verts[2].position.x = (float)w - 300.0f;
    verts[2].position.y = 300.0f;
    verts[0].color.r = 255; verts[0].color.g = 0; verts[0].color.b = 0; verts[0].color.a = 255;
    verts[1].color.r = 0; verts[1].color.g = 255; verts[1].color.b = 0; verts[1].color.a = 255;
    verts[2].color.r = 0; verts[2].color.g = 0; verts[2].color.b = 255; verts[2].color.a = 255;
    verts[0].tex_coord.x = verts[0].tex_coord.y = 0.0f;
    verts[1].tex_coord = verts[0].tex_coord;
    verts[2].tex_coord = verts[0].tex_coord;
    SDL_RenderGeometry(renderer, NULL, verts, 3, NULL, 0);
}

void __cdecl main(void)
{
    SDL_Window *window;
    SDL_Renderer *renderer;
    SDL_Texture *checker, *target, *yuv;
    SDL_AudioSpec want, have;
    SDL_AudioDeviceID audio;
    SDL_GameController *controllers[4];
    ThreadData threaddata;
    SDL_Thread *thread;
    SDL_bool quit = SDL_FALSE;
    Uint32 start, frames = 0;
    const char *locale_name = "unknown";
    SDL_Locale *locales;
    int i;

    SDL_zeroa(controllers);

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER | SDL_INIT_TIMER) < 0) {
        SDL_Log("SDL_Init failed: %s", SDL_GetError());
        return;
    }
    SDL_Log("SDL on %s, video driver %s, audio driver %s", SDL_GetPlatform(),
            SDL_GetCurrentVideoDriver(), SDL_GetCurrentAudioDriver());

    locales = SDL_GetPreferredLocales();
    if (locales && locales[0].language) {
        locale_name = locales[0].language;
    }
    SDL_Log("Preferred language: %s", locale_name);
    SDL_free(locales);

    TestSatelliteLibraries();

    window = SDL_CreateWindow("testsdl", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, 1280, 720, 0);
    if (!window) {
        SDL_Log("SDL_CreateWindow failed: %s", SDL_GetError());
        SDL_Quit();
        return;
    }
    renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!renderer) {
        SDL_Log("SDL_CreateRenderer failed: %s", SDL_GetError());
        SDL_Quit();
        return;
    }
    {
        SDL_RendererInfo info;
        SDL_GetRendererInfo(renderer, &info);
        SDL_Log("Renderer: %s", info.name);
    }

    checker = CreateCheckerboard(renderer);
    target = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, 128, 128);
    if (!target) {
        SDL_Log("SDL_CreateTexture(target) failed: %s", SDL_GetError());
    }
    yuv = CreateYUVTexture(renderer);

    SDL_zero(want);
    want.freq = 48000;
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = 1024;
    want.callback = AudioCallback;
    want.userdata = &have;
    audio = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (!audio) {
        SDL_Log("SDL_OpenAudioDevice failed: %s", SDL_GetError());
    } else {
        SDL_Log("Audio: %d Hz, %d channels, %d samples", have.freq, have.channels, have.samples);
        SDL_PauseAudioDevice(audio, 0);
    }

    threaddata.lock = SDL_CreateMutex();
    threaddata.cond = SDL_CreateCond();
    threaddata.counter = 0;
    threaddata.done = SDL_FALSE;
    thread = SDL_CreateThread(CounterThread, "counter", &threaddata);

    start = SDL_GetTicks();
    while (!quit && SDL_GetTicks() - start < TEST_SECONDS * 1000) {
        SDL_Event event;

        while (SDL_PollEvent(&event)) {
            switch (event.type) {
            case SDL_QUIT:
                quit = SDL_TRUE;
                break;
            case SDL_CONTROLLERDEVICEADDED:
                if (event.cdevice.which < 4 && !controllers[event.cdevice.which]) {
                    controllers[event.cdevice.which] = SDL_GameControllerOpen(event.cdevice.which);
                    SDL_Log("Controller added: %s", SDL_GameControllerName(controllers[event.cdevice.which]));
                    SDL_GameControllerRumble(controllers[event.cdevice.which], 0x4000, 0x4000, 250);
                }
                break;
            case SDL_CONTROLLERBUTTONDOWN:
                SDL_Log("Button %s pressed", SDL_GameControllerGetStringForButton((SDL_GameControllerButton)event.cbutton.button));
                break;
            case SDL_KEYDOWN:
                SDL_Log("Key %s pressed", SDL_GetKeyName(event.key.keysym.sym));
                break;
            default:
                break;
            }
        }

        for (i = 0; i < 4; ++i) {
            if (controllers[i] &&
                SDL_GameControllerGetButton(controllers[i], SDL_CONTROLLER_BUTTON_START) &&
                SDL_GameControllerGetButton(controllers[i], SDL_CONTROLLER_BUTTON_BACK)) {
                quit = SDL_TRUE;
            }
        }

        DrawFrame(renderer, checker, target, yuv, SDL_GetTicks() - start);
        ++frames;

        if (frames == 60) {
            Uint32 pixel = 0;
            SDL_Rect r;
            r.x = r.y = 0;
            r.w = r.h = 1;
            SDL_RenderReadPixels(renderer, &r, SDL_PIXELFORMAT_ARGB8888, &pixel, sizeof(pixel));
            SDL_Log("Pixel at 0,0: 0x%.8x", pixel);
        }

        SDL_RenderPresent(renderer);
    }

    SDL_Log("%u frames in %u ms", frames, SDL_GetTicks() - start);

    SDL_LockMutex(threaddata.lock);
    threaddata.done = SDL_TRUE;
    SDL_CondSignal(threaddata.cond);
    SDL_UnlockMutex(threaddata.lock);
    SDL_WaitThread(thread, &i);
    SDL_Log("Counter thread ran %d iterations", i);
    SDL_DestroyCond(threaddata.cond);
    SDL_DestroyMutex(threaddata.lock);

    if (audio) {
        SDL_CloseAudioDevice(audio);
    }
    for (i = 0; i < 4; ++i) {
        if (controllers[i]) {
            SDL_GameControllerClose(controllers[i]);
        }
    }
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
}
