/*
  Full screen streaming benchmark for the console render drivers.

  Many ported programs draw each frame into a full screen surface in software
  and show it with the renderer. This measures the ways they commonly do it:
  a new texture from the surface every frame, SDL_UpdateTexture() on one
  texture, and locking a streaming texture. Each phase of a frame is timed
  separately. Needs no input and quits when done; results go to the log.

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from the
  use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely.
*/
#include "SDL.h"

#define FRAMES 180

typedef enum
{
    METHOD_CREATE_EACH_FRAME,
    METHOD_UPDATE_TEXTURE,
    METHOD_LOCK_TEXTURE
} Method;

static const char *method_names[] = {
    "texture from surface every frame",
    "SDL_UpdateTexture",
    "SDL_LockTexture"
};

enum
{
    PHASE_SOFTWARE,
    PHASE_UPLOAD,
    PHASE_COPY,
    PHASE_PRESENT,
    NUM_PHASES
};

static const char *phase_names[NUM_PHASES] = { "software", "upload", "copy", "present" };

static Uint64 Now(void)
{
    return SDL_GetPerformanceCounter();
}

static double Ms(Uint64 ticks)
{
    return (double)ticks * 1000.0 / (double)SDL_GetPerformanceFrequency();
}

static void GetBestMode(int *w, int *h)
{
    SDL_DisplayMode mode;
    int i;

    *w = 1280;
    *h = 720;
    for (i = 0; i < SDL_GetNumDisplayModes(0); ++i) {
        if (SDL_GetDisplayMode(0, i, &mode) == 0 && (mode.h > *h || (mode.h == *h && mode.w > *w))) {
            *w = mode.w;
            *h = mode.h;
        }
    }
}

static void RunMethod(SDL_Renderer *renderer, SDL_Surface *surface, SDL_Surface *sprite, Method method)
{
    SDL_Texture *texture = NULL;
    Uint64 phase_ticks[NUM_PHASES] = { 0 };
    Uint64 start, t;
    SDL_Rect pos;
    int frame, i;

    if (method != METHOD_CREATE_EACH_FRAME) {
        texture = SDL_CreateTexture(renderer, surface->format->format,
                                    method == METHOD_LOCK_TEXTURE ? SDL_TEXTUREACCESS_STREAMING : SDL_TEXTUREACCESS_STATIC,
                                    surface->w, surface->h);
        if (!texture) {
            SDL_Log("BENCH %s: %s", method_names[method], SDL_GetError());
            return;
        }
    }

    start = Now();
    for (frame = 0; frame < FRAMES; ++frame) {
        void *pixels;
        int pitch;

        /* Draw in software, like ps3test */
        t = Now();
        SDL_FillRect(surface, NULL, SDL_MapRGB(surface->format, 0, 0, frame & 0xFF));
        pos.x = (frame * 7) % (surface->w - sprite->w);
        pos.y = (frame * 3) % (surface->h - sprite->h);
        SDL_BlitSurface(sprite, NULL, surface, &pos);
        phase_ticks[PHASE_SOFTWARE] += Now() - t;

        t = Now();
        SDL_RenderClear(renderer);
        switch (method) {
        case METHOD_CREATE_EACH_FRAME:
            texture = SDL_CreateTextureFromSurface(renderer, surface);
            break;
        case METHOD_UPDATE_TEXTURE:
            SDL_UpdateTexture(texture, NULL, surface->pixels, surface->pitch);
            break;
        case METHOD_LOCK_TEXTURE:
            if (SDL_LockTexture(texture, NULL, &pixels, &pitch) == 0) {
                for (i = 0; i < surface->h; ++i) {
                    SDL_memcpy((Uint8 *)pixels + i * pitch, (Uint8 *)surface->pixels + i * surface->pitch, surface->w * 4);
                }
                SDL_UnlockTexture(texture);
            }
            break;
        }
        phase_ticks[PHASE_UPLOAD] += Now() - t;

        t = Now();
        SDL_RenderCopy(renderer, texture, NULL, NULL);
        if (method == METHOD_CREATE_EACH_FRAME) {
            SDL_DestroyTexture(texture);
            texture = NULL;
        }
        phase_ticks[PHASE_COPY] += Now() - t;

        t = Now();
        SDL_RenderPresent(renderer);
        phase_ticks[PHASE_PRESENT] += Now() - t;
    }

    SDL_Log("BENCH %-34s %5.1f fps", method_names[method], FRAMES * 1000.0 / Ms(Now() - start));
    for (i = 0; i < NUM_PHASES; ++i) {
        SDL_Log("BENCH     %-10s %6.2f ms per frame", phase_names[i], Ms(phase_ticks[i]) / FRAMES);
    }
    if (texture) {
        SDL_DestroyTexture(texture);
    }
}

/* Frames per second presenting cleared frames, with vsync on or off */
static void RunVSync(SDL_Renderer *renderer, int vsync)
{
    Uint64 start;
    int frame;

    if (SDL_RenderSetVSync(renderer, vsync) < 0) {
        SDL_Log("BENCH SDL_RenderSetVSync(%d) failed: %s", vsync, SDL_GetError());
        return;
    }
    start = Now();
    for (frame = 0; frame < FRAMES; ++frame) {
        SDL_SetRenderDrawColor(renderer, 0, frame & 0xFF, 0, 255);
        SDL_RenderClear(renderer);
        SDL_RenderPresent(renderer);
    }
    SDL_Log("BENCH clear and present, vsync %-3s      %5.1f fps", vsync ? "on" : "off", FRAMES * 1000.0 / Ms(Now() - start));
}

int main(int argc, char *argv[])
{
    SDL_Window *window;
    SDL_Renderer *renderer;
    SDL_Surface *surface, *sprite;
    int w, h;

    if (SDL_Init(SDL_INIT_VIDEO) < 0) {
        SDL_Log("BENCH SDL_Init failed: %s", SDL_GetError());
        return 1;
    }
    GetBestMode(&w, &h);
    window = SDL_CreateWindow("benchstream", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, w, h, SDL_WINDOW_FULLSCREEN);
    renderer = window ? SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC) : NULL;
    if (!renderer) {
        SDL_Log("BENCH setup failed: %s", SDL_GetError());
        return 1;
    }
    SDL_GetWindowSize(window, &w, &h);

    /* Same surfaces as ps3test: a 32 bit screen and a blended text sized sprite */
    surface = SDL_CreateRGBSurface(0, w, h, 32, 0, 0, 0, 0);
    sprite = SDL_CreateRGBSurfaceWithFormat(0, 300, 60, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!surface || !sprite) {
        SDL_Log("BENCH out of memory");
        return 1;
    }
    SDL_FillRect(sprite, NULL, SDL_MapRGBA(sprite->format, 255, 255, 255, 160));
    SDL_SetSurfaceBlendMode(sprite, SDL_BLENDMODE_BLEND);

    SDL_Log("BENCH renderer %s, screen %dx%d, %d frames each", SDL_GetCurrentVideoDriver(), w, h, FRAMES);
    RunMethod(renderer, surface, sprite, METHOD_CREATE_EACH_FRAME);
    RunMethod(renderer, surface, sprite, METHOD_UPDATE_TEXTURE);
    RunMethod(renderer, surface, sprite, METHOD_LOCK_TEXTURE);
    RunVSync(renderer, 1);
    RunVSync(renderer, 0);
    RunVSync(renderer, 1);
    SDL_Log("BENCH done");

    SDL_FreeSurface(sprite);
    SDL_FreeSurface(surface);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
