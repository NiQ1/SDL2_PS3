/*
  Full screen streaming benchmark for the console render drivers.

  Many ported programs draw each frame into a full screen surface in software
  and show it with the renderer. This measures the ways they commonly do it:
  a new texture from the surface every frame, SDL_UpdateTexture() on one
  texture, and locking a streaming texture. Each phase of a frame is timed
  separately, and full screen and partial texture updates are checked by
  reading the screen back. Then full screen updates are timed and checked
  in each common texture format: opaque, blended, and as a render target.
  Wrong pixel counts are listed in that order. Last, YUV video textures are
  timed and checked against SDL's own conversion, at SD, 720p and 1080p, and
  with each conversion SDL_SetYUVConversionMode() can choose. Needs no input and quits when done; results go to
  the log. An argument NAME=VALUE sets the hint NAME, and any other sets
  SDL_HINT_PS3_RENDER_SPUS. While SDL_UpdateTexture() streams, another
  thread mixes audio like a game's audio callback and times each mix, to
  show how long audio waits for SPUs busy with texture copies.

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

/* An update from pixels on a thread's stack, which the PS3's SPUs can't
   reach: it has to be copied some other way, not crash */
#ifdef __PS3__
/* On the PS3, SPUs copy texture updates, and pixels on a thread's stack
   are in memory they reach differently. SDL's renderers are only meant to
   be used from one thread, so this only runs where it matters. */
typedef struct
{
    SDL_Renderer *renderer;
    SDL_Surface *readback;
} StackCheck;

static int SDLCALL CheckStackUpdate(void *data)
{
    StackCheck *check = (StackCheck *)data;
    Uint32 pixels[256 * 256];
    SDL_Surface *surface;
    SDL_Rect rect = { 0, 0, 256, 256 };
    int i;

    for (i = 0; i < 256 * 256; ++i) {
        pixels[i] = (Uint32)i * 2654435761u;
    }
    surface = SDL_CreateRGBSurfaceWithFormatFrom(pixels, 256, 256, 32, 256 * 4, check->readback->format->format);
    if (surface) {
        SDL_Log("BENCH check update from the stack at %p:", (void *)pixels);
        CheckUpdate(check->renderer, surface, check->readback, &rect);
        SDL_FreeSurface(surface);
    }
    return 0;
}
#endif /* __PS3__ */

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
#ifdef __PS3__
    {
        StackCheck check;
        SDL_Thread *thread;

        check.renderer = renderer;
        check.readback = readback;
        thread = SDL_CreateThreadWithStackSize(CheckStackUpdate, "stack check", 1024 * 1024, &check);
        SDL_WaitThread(thread, NULL);
    }
#endif
    SDL_FreeSurface(readback);
}

/* Every RGB format SDL has */
static const Uint32 formats[] = {
    SDL_PIXELFORMAT_ARGB8888, SDL_PIXELFORMAT_RGB888, SDL_PIXELFORMAT_ABGR8888, SDL_PIXELFORMAT_BGR888,
    SDL_PIXELFORMAT_RGBA8888, SDL_PIXELFORMAT_RGBX8888, SDL_PIXELFORMAT_BGRA8888, SDL_PIXELFORMAT_BGRX8888,
    SDL_PIXELFORMAT_ARGB2101010, SDL_PIXELFORMAT_RGB24, SDL_PIXELFORMAT_BGR24,
    SDL_PIXELFORMAT_RGB565, SDL_PIXELFORMAT_BGR565, SDL_PIXELFORMAT_ARGB1555, SDL_PIXELFORMAT_RGB555,
    SDL_PIXELFORMAT_ABGR1555, SDL_PIXELFORMAT_BGR555, SDL_PIXELFORMAT_RGBA5551, SDL_PIXELFORMAT_BGRA5551,
    SDL_PIXELFORMAT_ARGB4444, SDL_PIXELFORMAT_RGB444, SDL_PIXELFORMAT_ABGR4444, SDL_PIXELFORMAT_BGR444,
    SDL_PIXELFORMAT_RGBA4444, SDL_PIXELFORMAT_BGRA4444, SDL_PIXELFORMAT_RGB332
};

/* A pixel of 1 to 4 bytes, the way SDL stores it */
static void PutPixel(SDL_Surface *surface, int x, int y, Uint32 pixel)
{
    Uint8 *p = (Uint8 *)surface->pixels + y * surface->pitch + x * surface->format->BytesPerPixel;
    switch (surface->format->BytesPerPixel) {
    case 1:
        *p = (Uint8)pixel;
        break;
    case 2:
        *(Uint16 *)p = (Uint16)pixel;
        break;
    case 3:
#if SDL_BYTEORDER == SDL_BIG_ENDIAN
        p[0] = (Uint8)(pixel >> 16);
        p[1] = (Uint8)(pixel >> 8);
        p[2] = (Uint8)pixel;
#else
        p[0] = (Uint8)pixel;
        p[1] = (Uint8)(pixel >> 8);
        p[2] = (Uint8)(pixel >> 16);
#endif
        break;
    default:
        *(Uint32 *)p = pixel;
        break;
    }
}

#define FORMAT_FRAMES 60
#define TARGET_FRAMES 10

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
    SDL_Surface *surface, *expected, *readback, *opaque;
    SDL_Texture *texture;
    Uint64 update_ticks = 0, lock_ticks = 0, target_ticks = 0, t;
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
            PutPixel(surface, x, y, SDL_MapRGBA(surface->format, (Uint8)v, (Uint8)(v >> 8), (Uint8)(v >> 16), 255));
        }
    }
    expected = SDL_ConvertSurfaceFormat(surface, SDL_PIXELFORMAT_ARGB8888, 0);
    opaque = SDL_DuplicateSurface(surface); /* for the render target, as SDL can't convert to RGB332 */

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
                PutPixel(surface, x, y, SDL_MapRGBA(surface->format, (Uint8)v, (Uint8)(v >> 8), (Uint8)(v >> 16), (Uint8)(v >> 24)));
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
        if (opaque) {
            SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_NONE);
            for (frame = 0; frame < TARGET_FRAMES; ++frame) {
                t = Now();
                SDL_UpdateTexture(texture, NULL, opaque->pixels, opaque->pitch);
                target_ticks += Now() - t;
                SDL_RenderPresent(renderer);
            }
            target_wrong = CountWrong(renderer, texture, expected, readback, 2, &target_diff);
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

    SDL_Log("BENCH format %-12s update %6.2f ms, lock %6.2f ms, target %6.2f ms, %s (wrong pixels %d/%d/%d, max diff %d/%d/%d)",
            SDL_GetPixelFormatName(format) + 16, Ms(update_ticks) / FORMAT_FRAMES, Ms(lock_ticks) / FORMAT_FRAMES,
            Ms(target_ticks) / TARGET_FRAMES,
            (wrong || alpha_wrong || target_wrong) ? "FAILED" : "ok",
            wrong, alpha_wrong, target_wrong, max_diff, alpha_diff, target_diff);
    SDL_FreeSurface(expected);
    SDL_FreeSurface(opaque);
    SDL_FreeSurface(readback);
    SDL_FreeSurface(surface);
}

static const Uint32 yuv_formats[] = {
    SDL_PIXELFORMAT_IYUV, SDL_PIXELFORMAT_YV12, SDL_PIXELFORMAT_NV12, SDL_PIXELFORMAT_NV21,
    SDL_PIXELFORMAT_YUY2, SDL_PIXELFORMAT_UYVY, SDL_PIXELFORMAT_YVYU
};

/* Times video frame updates in a YUV format, drawn scaled to the screen,
   then checks one drawn at its own size against SDL's conversion */
static void RunYUV(SDL_Renderer *renderer, int screen_w, int screen_h, int w, int h, Uint32 format)
{
    const SDL_bool packed = (format == SDL_PIXELFORMAT_YUY2 || format == SDL_PIXELFORMAT_UYVY ||
                             format == SDL_PIXELFORMAT_YVYU) ? SDL_TRUE : SDL_FALSE;
    const int pitch = packed ? w * 2 : w;
    const size_t size = packed ? (size_t)w * h * 2 : (size_t)w * h * 3 / 2;
    Uint8 *frame_data = (Uint8 *)SDL_malloc(size);
    SDL_Surface *expected = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
    SDL_Surface *readback = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
    SDL_Texture *texture;
    Uint64 update_ticks = 0, lock_ticks = 0, copy_ticks = 0, t;
    SDL_Rect rect;
    int frame, x, y, wrong = 0, max_diff = 0;
    size_t i;
    Uint32 seed = 12345;

    if (!frame_data || !expected || !readback) {
        SDL_Log("BENCH out of memory");
        return;
    }
    /* Gradients with some noise, like video. Every byte, Y or U or V, is
       kept in 104-151 so the colors are all real ones; SDL's own conversion
       doesn't clamp colors far outside of RGB. */
    for (i = 0; i < size; ++i) {
        seed = seed * 1103515245u + 12345u;
        frame_data[i] = (Uint8)(104 + ((i * 7 / 64) + ((seed >> 16) & 15)) % 48);
    }

    texture = SDL_CreateTexture(renderer, format, SDL_TEXTUREACCESS_STREAMING, w, h);
    if (!texture) {
        SDL_Log("BENCH yuv %s: %s", SDL_GetPixelFormatName(format), SDL_GetError());
        return;
    }
    for (frame = 0; frame < FORMAT_FRAMES; ++frame) {
        t = Now();
        SDL_UpdateTexture(texture, NULL, frame_data, pitch);
        update_ticks += Now() - t;
        t = Now();
        SDL_RenderCopy(renderer, texture, NULL, NULL);
        SDL_RenderFlush(renderer);
        copy_ticks += Now() - t;
        SDL_RenderPresent(renderer);
    }
    for (frame = 0; frame < FORMAT_FRAMES; ++frame) {
        void *pixels;
        int lock_pitch;
        t = Now();
        if (SDL_LockTexture(texture, NULL, &pixels, &lock_pitch) == 0) {
            if (lock_pitch == pitch) {
                SDL_memcpy(pixels, frame_data, size);
            }
            SDL_UnlockTexture(texture);
        }
        lock_ticks += Now() - t;
        SDL_RenderCopy(renderer, texture, NULL, NULL);
        SDL_RenderPresent(renderer);
    }

    /* Drawn at its own size, if it fits */
    if (w <= screen_w && h <= screen_h) {
        SDL_UpdateTexture(texture, NULL, frame_data, pitch);
        SDL_ConvertPixels(w, h, format, frame_data, pitch, SDL_PIXELFORMAT_ARGB8888, expected->pixels, expected->pitch);
        rect.x = 0;
        rect.y = 0;
        rect.w = w;
        rect.h = h;
        SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
        SDL_RenderClear(renderer);
        SDL_RenderCopy(renderer, texture, NULL, &rect);
        SDL_RenderReadPixels(renderer, &rect, SDL_PIXELFORMAT_ARGB8888, readback->pixels, readback->pitch);
        SDL_RenderPresent(renderer);
        for (y = 0; y < h; ++y) {
            const Uint32 *a = (const Uint32 *)((const Uint8 *)expected->pixels + y * expected->pitch);
            const Uint32 *b = (const Uint32 *)((const Uint8 *)readback->pixels + y * readback->pitch);
            for (x = 0; x < w; ++x) {
                int c, diff = 0;
                for (c = 0; c < 24; c += 8) {
                    diff = SDL_max(diff, SDL_abs((int)((a[x] >> c) & 0xFF) - (int)((b[x] >> c) & 0xFF)));
                }
                max_diff = SDL_max(max_diff, diff);
                if (diff > 4) {
                    ++wrong;
                }
            }
        }
    }
    SDL_DestroyTexture(texture);

    SDL_Log("BENCH yuv %-5s %4dx%-4d update %6.2f ms, lock %6.2f ms, draw %5.2f ms, %s (%d wrong pixels, max diff %d)",
            SDL_GetPixelFormatName(format) + 16, w, h, Ms(update_ticks) / FORMAT_FRAMES, Ms(lock_ticks) / FORMAT_FRAMES,
            Ms(copy_ticks) / FORMAT_FRAMES, wrong ? "FAILED" : "ok", wrong, max_diff);
    SDL_FreeSurface(readback);
    SDL_FreeSurface(expected);
    SDL_free(frame_data);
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

/* Reading the whole screen back with SDL_RenderReadPixels(), checking it */
/* Draws noise with varied alpha, reads it back in every RGB format, and
   compares the bytes with what SDL_ConvertPixels() makes of a read in the
   format the pixels are kept in. With a target, from that render target. */
static void RunReadPixels(SDL_Renderer *renderer, int w, int h, SDL_Texture *target)
{
    const int count = 5;
    const Uint32 kept = target ? SDL_PIXELFORMAT_RGB888 : SDL_PIXELFORMAT_ARGB8888;
    SDL_Surface *noise = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
    Uint8 *reference = (Uint8 *)SDL_malloc((size_t)w * h * 4);
    Uint8 *got = (Uint8 *)SDL_malloc((size_t)w * h * 4);
    Uint8 *expected = (Uint8 *)SDL_malloc((size_t)w * h * 4);
    SDL_Texture *texture = NULL;
    size_t f;
    int x, y;

    if (noise) {
        for (y = 0; y < h; ++y) {
            for (x = 0; x < w; ++x) {
                const Uint32 v = (Uint32)(x * 2654435761u) ^ (Uint32)(y * 40503u) ^ (Uint32)(x * y * 7u);
                ((Uint32 *)((Uint8 *)noise->pixels + y * noise->pitch))[x] = v;
            }
        }
        texture = SDL_CreateTextureFromSurface(renderer, noise);
    }
    if (!texture || !reference || !got || !expected) {
        SDL_Log("BENCH read pixels: %s", SDL_GetError());
        goto done;
    }
    SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_NONE);

    for (f = 0; f < SDL_arraysize(formats); ++f) {
        const Uint32 format = formats[f];
        const int bpp = SDL_BYTESPERPIXEL(format);
        const int pitch = w * bpp;
        Uint64 total = 0;
        int i, wrong = 0, first = -1;

        /* SDL leaves the padding byte of some formats as it was, so both start the same */
        SDL_memset(got, 0xA5, (size_t)w * h * 4);
        SDL_memset(expected, 0xA5, (size_t)w * h * 4);

        for (i = 0; i < count; ++i) {
            Uint64 start;
            SDL_SetRenderTarget(renderer, target);
            SDL_RenderCopy(renderer, texture, NULL, NULL);
            start = Now();
            if (SDL_RenderReadPixels(renderer, NULL, format, got, pitch) < 0) {
                SDL_Log("BENCH read pixels %s: %s", SDL_GetPixelFormatName(format), SDL_GetError());
                break;
            }
            total += Now() - start;
            if (i == count - 1) {
                SDL_RenderReadPixels(renderer, NULL, kept, reference, w * 4);
            }
            SDL_SetRenderTarget(renderer, NULL);
            SDL_RenderPresent(renderer);
        }
        if (format == SDL_PIXELFORMAT_RGB332) {
            /* SDL_ConvertPixels() can't make RGB332: it writes the same value
               for every pixel, or none */
            SDL_PixelFormat *from = SDL_AllocFormat(kept), *to = SDL_AllocFormat(format);
            for (i = 0; i < w * h; ++i) {
                Uint8 r, g, b, a;
                SDL_GetRGBA(((Uint32 *)reference)[i], from, &r, &g, &b, &a);
                expected[i] = (Uint8)SDL_MapRGBA(to, r, g, b, a);
            }
            SDL_FreeFormat(from);
            SDL_FreeFormat(to);
        } else {
            SDL_ConvertPixels(w, h, kept, reference, w * 4, format, expected, pitch);
        }
        for (i = 0; i < w * h; ++i) {
            if (SDL_memcmp(got + (size_t)i * bpp, expected + (size_t)i * bpp, bpp) != 0) {
                if (first < 0) {
                    first = i;
                }
                ++wrong;
            }
        }
        if (first < 0) {
            SDL_Log("BENCH read pixels %-6s %-12s %6.2f ms, ok", target ? "target" : "screen",
                    SDL_GetPixelFormatName(format) + 16, Ms(total) / count);
        } else {
            Uint32 g = 0, e = 0;
            SDL_memcpy((Uint8 *)&g + 4 - bpp, got + (size_t)first * bpp, bpp);
            SDL_memcpy((Uint8 *)&e + 4 - bpp, expected + (size_t)first * bpp, bpp);
            SDL_Log("BENCH read pixels %-6s %-12s %6.2f ms, WRONG (%d wrong pixels, first %d,%d: %08X, SDL %08X, of %08X)",
                    target ? "target" : "screen", SDL_GetPixelFormatName(format) + 16, Ms(total) / count, wrong,
                    first % w, first / w, (unsigned)g, (unsigned)e, (unsigned)((Uint32 *)reference)[first]);
        }
    }

done:
    SDL_DestroyTexture(texture);
    SDL_FreeSurface(noise);
    SDL_free(reference);
    SDL_free(got);
    SDL_free(expected);
}

/* SDL_UpdateWindowSurface(), as software rendered games use it */
static void RunWindowSurface(SDL_Window *window, SDL_Surface *surface, SDL_Surface *sprite)
{
    SDL_Surface *screen = SDL_GetWindowSurface(window);
    Uint64 start, blit = 0, update = 0;
    int frame;

    if (!screen) {
        SDL_Log("BENCH window surface: %s", SDL_GetError());
        return;
    }
    start = Now();
    for (frame = 0; frame < FRAMES; ++frame) {
        SDL_Rect dst;
        Uint64 t = Now();

        SDL_FillRect(surface, NULL, SDL_MapRGB(surface->format, 0, frame & 0xFF, 0x40));
        dst.x = (frame * 7) % (surface->w - sprite->w);
        dst.y = (frame * 3) % (surface->h - sprite->h);
        SDL_BlitSurface(sprite, NULL, surface, &dst);
        SDL_BlitSurface(surface, NULL, screen, NULL);
        blit += Now() - t;
        t = Now();
        SDL_UpdateWindowSurface(window);
        update += Now() - t;
    }
    SDL_Log("BENCH window surface %s              %5.1f fps, draw+blit %6.2f ms, update %6.2f ms",
            SDL_GetPixelFormatName(screen->format->format), FRAMES * 1000.0 / Ms(Now() - start),
            Ms(blit) / FRAMES, Ms(update) / FRAMES);
}

/* Mixes 4 KB of audio every 2 ms, like SDL_mixer in an audio callback on
   SDL's audio thread, timing each mix */
static SDL_atomic_t mixing;
static int mixes, slow_mixes;
static double mix_total_us, mix_worst_us;

static int SDLCALL MixThread(void *data)
{
    Uint8 *dst = (Uint8 *)SDL_calloc(1, 4096);
    Uint8 *src = (Uint8 *)SDL_malloc(4096);
    int i;

    (void)data;
    if (!dst || !src) {
        return 1;
    }
    SDL_SetThreadPriority(SDL_THREAD_PRIORITY_TIME_CRITICAL); /* like SDL's audio thread */
    SDL_MixAudioFormat(dst, src, AUDIO_S16MSB, 4096, 96); /* starts the SPU task, untimed */
    for (i = 0; i < 4096; ++i) {
        src[i] = (Uint8)(i * 7);
    }
    while (SDL_AtomicGet(&mixing)) {
        const Uint64 start = SDL_GetPerformanceCounter();
        double us;

        SDL_MixAudioFormat(dst, src, AUDIO_S16MSB, 4096, 96);
        us = (double)(SDL_GetPerformanceCounter() - start) * 1e6 / (double)SDL_GetPerformanceFrequency();
        ++mixes;
        mix_total_us += us;
        if (us > mix_worst_us) {
            mix_worst_us = us;
        }
        if (us > 100.0) {
            ++slow_mixes;
        }
        SDL_Delay(2);
    }
    SDL_free(dst);
    SDL_free(src);
    return 0;
}

static void RunMethodWithAudio(SDL_Renderer *renderer, SDL_Surface *surface, SDL_Surface *sprite)
{
    SDL_Thread *thread;

    mixes = slow_mixes = 0;
    mix_total_us = mix_worst_us = 0.0;
    SDL_AtomicSet(&mixing, 1);
    thread = SDL_CreateThread(MixThread, "mix", NULL);
    RunMethod(renderer, surface, sprite, METHOD_UPDATE_TEXTURE);
    SDL_AtomicSet(&mixing, 0);
    SDL_WaitThread(thread, NULL);
    SDL_Log("BENCH     audio mixed meanwhile: %d mixes of 4 KB, average %.1f us, worst %.1f us, %d over 100 us",
            mixes, mixes ? mix_total_us / mixes : 0.0, mix_worst_us, slow_mixes);
}

int main(int argc, char *argv[])
{
    SDL_Window *window;
    SDL_Renderer *renderer;
    SDL_Surface *surface, *sprite;
    int w, h, i;

    for (i = 1; i < argc; ++i) {
        char *equals = SDL_strchr(argv[i], '=');

        if (equals) {
            *equals = '\0';
            SDL_SetHint(argv[i], equals + 1);
            *equals = '=';
        } else {
            SDL_SetHint(SDL_HINT_PS3_RENDER_SPUS, argv[i]);
        }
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

    SDL_Log("BENCH renderer %s, screen %dx%d, %d frames each", SDL_GetCurrentVideoDriver(), w, h, FRAMES);
    for (i = 1; i < argc; ++i) {
        SDL_Log("BENCH argument %s", argv[i]);
    }
    RunMethod(renderer, surface, sprite, METHOD_CREATE_EACH_FRAME);
    RunMethod(renderer, surface, sprite, METHOD_UPDATE_TEXTURE);
    RunMethod(renderer, surface, sprite, METHOD_LOCK_TEXTURE);
    RunMethodWithAudio(renderer, surface, sprite);
    RunVSync(renderer, 1);
    RunVSync(renderer, 0);
    RunVSync(renderer, 1);
    CheckUpdates(renderer, surface);
    for (i = 0; i < (int)SDL_arraysize(formats); ++i) {
        RunFormat(renderer, w, h, formats[i]);
    }
    for (i = 0; i < (int)SDL_arraysize(yuv_formats); ++i) {
        RunYUV(renderer, w, h, 640, 480, yuv_formats[i]);
        RunYUV(renderer, w, h, 1280, 720, yuv_formats[i]);
        RunYUV(renderer, w, h, 1920, 1080, yuv_formats[i]);
    }
    /* Each conversion, chosen by the program instead of by resolution */
    for (i = SDL_YUV_CONVERSION_JPEG; i <= SDL_YUV_CONVERSION_BT709; ++i) {
        static const char *names[] = { "JPEG", "BT601", "BT709" };
        SDL_SetYUVConversionMode((SDL_YUV_CONVERSION_MODE)i);
        SDL_Log("BENCH yuv conversion %s", names[i]);
        RunYUV(renderer, w, h, 640, 480, SDL_PIXELFORMAT_IYUV);
        RunYUV(renderer, w, h, 1280, 720, SDL_PIXELFORMAT_NV12);
        RunYUV(renderer, w, h, 1280, 720, SDL_PIXELFORMAT_YUY2);
    }
    SDL_SetYUVConversionMode(SDL_YUV_CONVERSION_AUTOMATIC);
    RunReadPixels(renderer, w, h, NULL);
    {
        SDL_Texture *target = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGB888, SDL_TEXTUREACCESS_TARGET, w, h);
        if (target) {
            RunReadPixels(renderer, w, h, target);
            SDL_DestroyTexture(target);
        }
    }
    SDL_DestroyRenderer(renderer);
    RunWindowSurface(window, surface, sprite);
    SDL_Log("BENCH done");

    SDL_FreeSurface(sprite);
    SDL_FreeSurface(surface);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
