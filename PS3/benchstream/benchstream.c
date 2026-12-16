/*
  Full screen streaming benchmark for the console render drivers.

  Many ported programs draw each frame into a full screen surface in software
  and show it with the renderer. This measures the ways they commonly do it:
  a new texture from the surface every frame, SDL_UpdateTexture() on one
  texture, and locking a streaming texture. Each phase of a frame is timed
  separately, and full screen and partial texture updates are checked by
  reading the screen back. Then full screen updates are timed and checked
  in each common texture format: opaque, blended, and as a render target.
  Wrong pixel counts are listed in that order. Needs no input and quits when done; results go to
  the log. An optional argument sets SDL_HINT_PS3_RENDER_SPUS.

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

/* Checks that an update of 'rect' shows the surface's pixels there */
static void CheckUpdate(SDL_Renderer *renderer, SDL_Surface *surface, SDL_Surface *readback, const SDL_Rect *rect)
{
    SDL_Texture *texture;
    const Uint8 *src = (const Uint8 *)surface->pixels + rect->y * surface->pitch + rect->x * 4;
    int x, y, wrong = 0;

    texture = SDL_CreateTexture(renderer, surface->format->format, SDL_TEXTUREACCESS_STATIC, surface->w, surface->h);
    if (!texture) {
        SDL_Log("BENCH check: %s", SDL_GetError());
        return;
    }
    SDL_UpdateTexture(texture, rect, src, surface->pitch);
    SDL_RenderClear(renderer);
    SDL_RenderCopy(renderer, texture, rect, rect);
    SDL_RenderReadPixels(renderer, rect, readback->format->format, readback->pixels, readback->pitch);
    SDL_RenderPresent(renderer);
    SDL_DestroyTexture(texture);

    for (y = 0; y < rect->h; ++y) {
        const Uint32 *a = (const Uint32 *)(src + y * surface->pitch);
        const Uint32 *b = (const Uint32 *)((const Uint8 *)readback->pixels + y * readback->pitch);
        for (x = 0; x < rect->w; ++x) {
            if (((a[x] ^ b[x]) & 0x00FFFFFF) != 0) {
                ++wrong;
            }
        }
    }
    SDL_Log("BENCH check update %4dx%-4d at %4d,%-4d %s (%d wrong pixels)", rect->w, rect->h, rect->x, rect->y,
            wrong ? "FAILED" : "ok", wrong);
}

static void CheckUpdates(SDL_Renderer *renderer, SDL_Surface *surface)
{
    SDL_Surface *readback = SDL_CreateRGBSurfaceWithFormat(0, surface->w, surface->h, 32, surface->format->format);
    SDL_Rect rect;
    int x, y;

    if (!readback) {
        return;
    }
    for (y = 0; y < surface->h; ++y) {
        Uint32 *row = (Uint32 *)((Uint8 *)surface->pixels + y * surface->pitch);
        for (x = 0; x < surface->w; ++x) {
            row[x] = (Uint32)(x * 2654435761u) ^ (Uint32)(y * 40503u) ^ (Uint32)(x << 8);
        }
    }
    rect.x = 0; rect.y = 0; rect.w = surface->w; rect.h = surface->h;
    CheckUpdate(renderer, surface, readback, &rect); /* whole rows, one run */
    rect.x = 16; rect.y = 8; rect.w = 1024; rect.h = 500;
    CheckUpdate(renderer, surface, readback, &rect); /* aligned part of the rows */
    rect.x = 3; rect.y = 5; rect.w = surface->w - 10; rect.h = 300;
    CheckUpdate(renderer, surface, readback, &rect); /* unaligned, copied by the CPU */
    SDL_FreeSurface(readback);
}

static const Uint32 formats[] = {
    SDL_PIXELFORMAT_ARGB8888, SDL_PIXELFORMAT_RGB888, SDL_PIXELFORMAT_ABGR8888, SDL_PIXELFORMAT_BGR888,
    SDL_PIXELFORMAT_RGBA8888, SDL_PIXELFORMAT_RGBX8888, SDL_PIXELFORMAT_BGRA8888, SDL_PIXELFORMAT_BGRX8888,
    SDL_PIXELFORMAT_RGB565, SDL_PIXELFORMAT_ARGB1555, SDL_PIXELFORMAT_RGB555, SDL_PIXELFORMAT_ARGB4444,
    SDL_PIXELFORMAT_RGB444
};

#define FORMAT_FRAMES 60

/* Draws 'texture' over black and counts the pixels that differ from 'expected' by more than 'allowed' */
static int CountWrong(SDL_Renderer *renderer, SDL_Texture *texture, SDL_Surface *expected, SDL_Surface *readback,
                      int allowed, int *max_diff)
{
    int x, y, wrong = 0;

    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    SDL_RenderCopy(renderer, texture, NULL, NULL);
    SDL_RenderReadPixels(renderer, NULL, SDL_PIXELFORMAT_ARGB8888, readback->pixels, readback->pitch);
    SDL_RenderPresent(renderer);

    *max_diff = 0;
    for (y = 0; y < expected->h; ++y) {
        const Uint32 *a = (const Uint32 *)((const Uint8 *)expected->pixels + y * expected->pitch);
        const Uint32 *b = (const Uint32 *)((const Uint8 *)readback->pixels + y * readback->pitch);
        for (x = 0; x < expected->w; ++x) {
            int c, diff = 0;
            for (c = 0; c < 24; c += 8) {
                const int d = SDL_abs((int)((a[x] >> c) & 0xFF) - (int)((b[x] >> c) & 0xFF));
                diff = SDL_max(diff, d);
            }
            *max_diff = SDL_max(*max_diff, diff);
            if (diff > allowed) {
                ++wrong;
            }
        }
    }
    return wrong;
}

/* What blending 'surface' over black gives, worked out in software */
static SDL_Surface *BlendOverBlack(SDL_Surface *surface)
{
    SDL_Surface *result = SDL_CreateRGBSurfaceWithFormat(0, surface->w, surface->h, 32, SDL_PIXELFORMAT_ARGB8888);
    if (result) {
        SDL_FillRect(result, NULL, SDL_MapRGBA(result->format, 0, 0, 0, 255));
        SDL_SetSurfaceBlendMode(surface, SDL_BLENDMODE_BLEND);
        SDL_BlitSurface(surface, NULL, result, NULL);
        SDL_SetSurfaceBlendMode(surface, SDL_BLENDMODE_NONE);
    }
    return result;
}

/* Times full screen updates in one format, then checks what's shown */
static void RunFormat(SDL_Renderer *renderer, int w, int h, Uint32 format)
{
    SDL_Surface *surface, *expected, *readback;
    SDL_Texture *texture;
    Uint64 update_ticks = 0, lock_ticks = 0, t;
    int frame, x, y, wrong = 0, max_diff = 0;
    int alpha_wrong = 0, alpha_diff = 0, target_wrong = -1, target_diff = 0;

    surface = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, format);
    readback = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!surface || !readback) {
        SDL_Log("BENCH format %s: %s", SDL_GetPixelFormatName(format), SDL_GetError());
        return;
    }
    /* Opaque, so blending doesn't matter */
    for (y = 0; y < h; ++y) {
        for (x = 0; x < w; ++x) {
            const Uint32 v = (Uint32)(x * 2654435761u) ^ (Uint32)(y * 40503u);
            const Uint32 pixel = SDL_MapRGBA(surface->format, (Uint8)v, (Uint8)(v >> 8), (Uint8)(v >> 16), 255);
            Uint8 *p = (Uint8 *)surface->pixels + y * surface->pitch + x * surface->format->BytesPerPixel;
            if (surface->format->BytesPerPixel == 2) {
                *(Uint16 *)p = (Uint16)pixel;
            } else {
                *(Uint32 *)p = pixel;
            }
        }
    }
    expected = SDL_ConvertSurfaceFormat(surface, SDL_PIXELFORMAT_ARGB8888, 0);

    /* SDL_UpdateTexture */
    texture = SDL_CreateTexture(renderer, format, SDL_TEXTUREACCESS_STATIC, w, h);
    if (!texture || !expected) {
        SDL_Log("BENCH format %s: %s", SDL_GetPixelFormatName(format), SDL_GetError());
        return;
    }
    SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_NONE);
    for (frame = 0; frame < FORMAT_FRAMES; ++frame) {
        t = Now();
        SDL_UpdateTexture(texture, NULL, surface->pixels, surface->pitch);
        update_ticks += Now() - t;
        SDL_RenderCopy(renderer, texture, NULL, NULL);
        SDL_RenderPresent(renderer);
    }
    wrong = CountWrong(renderer, texture, expected, readback, 2, &max_diff);

    /* Alpha, blended over black */
    if (SDL_ISPIXELFORMAT_ALPHA(format)) {
        SDL_Surface *blended;
        for (y = 0; y < h; ++y) {
            for (x = 0; x < w; ++x) {
                const Uint32 v = (Uint32)(x * 2654435761u) ^ (Uint32)(y * 40503u);
                const Uint32 pixel = SDL_MapRGBA(surface->format, (Uint8)v, (Uint8)(v >> 8), (Uint8)(v >> 16), (Uint8)(v >> 24));
                Uint8 *p = (Uint8 *)surface->pixels + y * surface->pitch + x * surface->format->BytesPerPixel;
                if (surface->format->BytesPerPixel == 2) {
                    *(Uint16 *)p = (Uint16)pixel;
                } else {
                    *(Uint32 *)p = pixel;
                }
            }
        }
        blended = BlendOverBlack(surface);
        SDL_UpdateTexture(texture, NULL, surface->pixels, surface->pitch);
        SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
        alpha_wrong = blended ? CountWrong(renderer, texture, blended, readback, 3, &alpha_diff) : -1;
        SDL_FreeSurface(blended);
    }
    SDL_DestroyTexture(texture);

    /* A render target in this format, given its pixels by an update */
    texture = SDL_CreateTexture(renderer, format, SDL_TEXTUREACCESS_TARGET, w, h);
    if (texture) {
        SDL_Surface *opaque = SDL_ConvertSurfaceFormat(expected, format, 0);
        if (opaque) {
            SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_NONE);
            SDL_UpdateTexture(texture, NULL, opaque->pixels, opaque->pitch);
            target_wrong = CountWrong(renderer, texture, expected, readback, 2, &target_diff);
            SDL_FreeSurface(opaque);
        }
        SDL_DestroyTexture(texture);
    }

    /* SDL_LockTexture, filled row by row */
    texture = SDL_CreateTexture(renderer, format, SDL_TEXTUREACCESS_STREAMING, w, h);
    if (texture) {
        for (frame = 0; frame < FORMAT_FRAMES; ++frame) {
            void *pixels;
            int pitch;
            t = Now();
            if (SDL_LockTexture(texture, NULL, &pixels, &pitch) == 0) {
                for (y = 0; y < h; ++y) {
                    SDL_memcpy((Uint8 *)pixels + y * pitch, (Uint8 *)surface->pixels + y * surface->pitch,
                               (size_t)w * surface->format->BytesPerPixel);
                }
                SDL_UnlockTexture(texture);
            }
            lock_ticks += Now() - t;
            SDL_RenderCopy(renderer, texture, NULL, NULL);
            SDL_RenderPresent(renderer);
        }
        SDL_DestroyTexture(texture);
    }

    SDL_Log("BENCH format %-24s update %6.2f ms, lock %6.2f ms, %s (wrong pixels %d/%d/%d, max diff %d/%d/%d)",
            SDL_GetPixelFormatName(format) + 16, Ms(update_ticks) / FORMAT_FRAMES, Ms(lock_ticks) / FORMAT_FRAMES,
            (wrong || alpha_wrong || target_wrong) ? "FAILED" : "ok",
            wrong, alpha_wrong, target_wrong, max_diff, alpha_diff, target_diff);
    SDL_FreeSurface(expected);
    SDL_FreeSurface(readback);
    SDL_FreeSurface(surface);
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
    int w, h, i;

    if (argc > 1) {
        SDL_SetHint(SDL_HINT_PS3_RENDER_SPUS, argv[1]);
    }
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

    SDL_Log("BENCH renderer %s, screen %dx%d, %d frames each, SPUs hint %s", SDL_GetCurrentVideoDriver(), w, h, FRAMES,
            argc > 1 ? argv[1] : "default");
    RunMethod(renderer, surface, sprite, METHOD_CREATE_EACH_FRAME);
    RunMethod(renderer, surface, sprite, METHOD_UPDATE_TEXTURE);
    RunMethod(renderer, surface, sprite, METHOD_LOCK_TEXTURE);
    RunVSync(renderer, 1);
    RunVSync(renderer, 0);
    RunVSync(renderer, 1);
    CheckUpdates(renderer, surface);
    for (i = 0; i < (int)SDL_arraysize(formats); ++i) {
        RunFormat(renderer, w, h, formats[i]);
    }
    SDL_Log("BENCH done");

    SDL_FreeSurface(sprite);
    SDL_FreeSurface(surface);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
