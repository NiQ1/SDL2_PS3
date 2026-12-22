/*
  Copyright (C) 1997-2025 Sam Lantinga <slouken@libsdl.org>

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely.
*/

/*
  Renderer correctness test.

  Draws the same scenes with the window's renderer and with SDL's software
  renderer, reads the pixels back and compares them. Pixels count as
  different when a channel differs by more than TOLERANCE; GPUs and the
  software renderer rasterize edges a little differently, so each scene
  allows a small share of different pixels. Needs no input and quits when
  done; results go to the log as RCMP lines.

  An optional argument picks the scenes to run, as indices between commas,
  like ",3,7,"; failing scenes then also log a map of both images.
*/
#include "SDL.h"

#define W 320
#define H 240
#define TOLERANCE 3

typedef struct
{
    SDL_Texture *sprite;    /* 64x64 ARGB with varying alpha */
    SDL_Texture *opaque;    /* 64x64 RGB888 */
    SDL_Texture *small;     /* 8x8 ARGB for scaling */
    SDL_Texture *streaming; /* 32x32 ARGB streaming */
    SDL_Texture *target;    /* 100x80 render target */
} Resources;

typedef struct
{
    const char *name;
    void (*draw)(SDL_Renderer *renderer, Resources *res);
    double allowed_percent; /* share of pixels that may differ */
} Scene;

static SDL_Surface *CreateSpriteSurface(void)
{
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, 64, 64, 32, SDL_PIXELFORMAT_ARGB8888);
    int x, y;
    for (y = 0; y < 64; ++y) {
        Uint32 *row = (Uint32 *)((Uint8 *)s->pixels + y * s->pitch);
        for (x = 0; x < 64; ++x) {
            const int dx = x - 32, dy = y - 32;
            Uint32 a = (dx * dx + dy * dy < 30 * 30) ? (Uint32)(255 - (dx * dx + dy * dy) * 255 / 900) : 0;
            Uint32 r = (Uint32)(x * 4), g = (Uint32)(y * 4), b = ((x / 8 + y / 8) & 1) ? 255 : 40;
            row[x] = (a << 24) | (r << 16) | (g << 8) | b;
        }
    }
    return s;
}

static SDL_Surface *CreateOpaqueSurface(void)
{
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, 64, 64, 32, SDL_PIXELFORMAT_RGB888);
    int x, y;
    for (y = 0; y < 64; ++y) {
        Uint32 *row = (Uint32 *)((Uint8 *)s->pixels + y * s->pitch);
        for (x = 0; x < 64; ++x) {
            /* Garbage in the unused byte must not show up as alpha */
            row[x] = 0x12000000 | ((Uint32)(255 - x * 4) << 16) | ((Uint32)(x * 2 + y * 2) << 8) | (Uint32)(y * 4);
        }
    }
    return s;
}

static SDL_Surface *CreateSmallSurface(void)
{
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, 8, 8, 32, SDL_PIXELFORMAT_ARGB8888);
    int x, y;
    for (y = 0; y < 8; ++y) {
        Uint32 *row = (Uint32 *)((Uint8 *)s->pixels + y * s->pitch);
        for (x = 0; x < 8; ++x) {
            row[x] = ((x + y) & 1) ? 0xFFFF4000 : ((x < 4) ? 0xFF00C0FF : 0x8000FF00);
        }
    }
    return s;
}

static int CreateResources(SDL_Renderer *renderer, Resources *res)
{
    SDL_Surface *s;

    SDL_zerop(res);
    s = CreateSpriteSurface();
    res->sprite = SDL_CreateTextureFromSurface(renderer, s);
    SDL_FreeSurface(s);
    s = CreateOpaqueSurface();
    res->opaque = SDL_CreateTextureFromSurface(renderer, s);
    SDL_FreeSurface(s);
    s = CreateSmallSurface();
    res->small = SDL_CreateTextureFromSurface(renderer, s);
    SDL_FreeSurface(s);
    res->streaming = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, 32, 32);
    res->target = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, 100, 80);
    if (!res->sprite || !res->opaque || !res->small || !res->streaming || !res->target) {
        SDL_Log("RCMP couldn't create textures: %s", SDL_GetError());
        return -1;
    }
    return 0;
}

static void DestroyResources(Resources *res)
{
    SDL_DestroyTexture(res->sprite);
    SDL_DestroyTexture(res->opaque);
    SDL_DestroyTexture(res->small);
    SDL_DestroyTexture(res->streaming);
    SDL_DestroyTexture(res->target);
}

static void Background(SDL_Renderer *r)
{
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(r, 40, 60, 90, 255);
    SDL_RenderClear(r);
}

static void Rect(SDL_Renderer *r, int x, int y, int w, int h, Uint8 cr, Uint8 cg, Uint8 cb, Uint8 ca, SDL_BlendMode mode)
{
    SDL_Rect rect;
    rect.x = x;
    rect.y = y;
    rect.w = w;
    rect.h = h;
    SDL_SetRenderDrawBlendMode(r, mode);
    SDL_SetRenderDrawColor(r, cr, cg, cb, ca);
    SDL_RenderFillRect(r, &rect);
}

static void Copy(SDL_Renderer *r, SDL_Texture *t, int x, int y, int w, int h)
{
    SDL_Rect dst;
    dst.x = x;
    dst.y = y;
    dst.w = w;
    dst.h = h;
    SDL_RenderCopy(r, t, NULL, &dst);
}

static void SceneClear(SDL_Renderer *r, Resources *res)
{
    SDL_SetRenderDrawColor(r, 200, 100, 50, 255);
    SDL_RenderClear(r);
}

static void SceneFillOpaque(SDL_Renderer *r, Resources *res)
{
    Background(r);
    Rect(r, 10, 10, 100, 50, 255, 0, 0, 255, SDL_BLENDMODE_NONE);
    Rect(r, 60, 40, 100, 50, 0, 255, 0, 128, SDL_BLENDMODE_NONE);
    Rect(r, 0, 200, 320, 40, 0, 0, 255, 255, SDL_BLENDMODE_NONE);
    Rect(r, 300, 0, 20, 240, 255, 255, 0, 255, SDL_BLENDMODE_NONE);
    Rect(r, 150, 120, 1, 1, 255, 255, 255, 255, SDL_BLENDMODE_NONE);
}

static void SceneFillBlended(SDL_Renderer *r, Resources *res)
{
    Background(r);
    Rect(r, 10, 10, 120, 100, 255, 0, 0, 255, SDL_BLENDMODE_NONE);
    Rect(r, 60, 40, 120, 100, 0, 255, 0, 128, SDL_BLENDMODE_BLEND);
    Rect(r, 160, 20, 100, 80, 100, 50, 200, 255, SDL_BLENDMODE_ADD);
    Rect(r, 30, 140, 100, 80, 128, 255, 64, 255, SDL_BLENDMODE_MOD);
    Rect(r, 180, 140, 100, 80, 200, 128, 255, 100, SDL_BLENDMODE_MUL);
}

static void ScenePoints(SDL_Renderer *r, Resources *res)
{
    int x, y;
    Background(r);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
    for (y = 5; y < H; y += 10) {
        for (x = 5; x < W; x += 10) {
            SDL_SetRenderDrawColor(r, (Uint8)x, (Uint8)y, 255, 255);
            SDL_RenderDrawPoint(r, x, y);
        }
    }
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(r, 255, 255, 255, 128);
    SDL_RenderDrawPoint(r, 0, 0);
    SDL_RenderDrawPoint(r, W - 1, H - 1);
}

static void SceneLines(SDL_Renderer *r, Resources *res)
{
    SDL_Point poly[5] = { { 200, 30 }, { 300, 30 }, { 300, 130 }, { 200, 130 }, { 200, 30 } };
    Background(r);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(r, 255, 255, 0, 255);
    SDL_RenderDrawLine(r, 10, 10, 150, 10);   /* horizontal */
    SDL_RenderDrawLine(r, 10, 20, 10, 200);   /* vertical */
    SDL_SetRenderDrawColor(r, 0, 255, 255, 255);
    SDL_RenderDrawLines(r, poly, 5);
    SDL_SetRenderDrawColor(r, 255, 0, 255, 255);
    SDL_RenderDrawLine(r, 30, 30, 130, 130);  /* diagonal */
}

static void SceneCopyOpaque(SDL_Renderer *r, Resources *res)
{
    Background(r);
    SDL_SetTextureBlendMode(res->sprite, SDL_BLENDMODE_NONE);
    Copy(r, res->sprite, 10, 10, 64, 64);
    SDL_SetTextureBlendMode(res->opaque, SDL_BLENDMODE_NONE);
    Copy(r, res->opaque, 100, 10, 64, 64);
    Copy(r, res->opaque, 290, 200, 64, 64); /* partly outside */
    Copy(r, res->opaque, -30, 180, 64, 64);
}

static void SceneCopyBlended(SDL_Renderer *r, Resources *res)
{
    Background(r);
    Rect(r, 0, 0, 160, 240, 255, 255, 255, 255, SDL_BLENDMODE_NONE);
    SDL_SetTextureBlendMode(res->sprite, SDL_BLENDMODE_BLEND);
    Copy(r, res->sprite, 10, 10, 64, 64);
    Copy(r, res->sprite, 130, 10, 64, 64);
    SDL_SetTextureBlendMode(res->sprite, SDL_BLENDMODE_ADD);
    Copy(r, res->sprite, 10, 90, 64, 64);
    Copy(r, res->sprite, 200, 90, 64, 64);
    SDL_SetTextureBlendMode(res->sprite, SDL_BLENDMODE_MOD);
    Copy(r, res->sprite, 10, 170, 64, 64);
    SDL_SetTextureBlendMode(res->sprite, SDL_BLENDMODE_MUL);
    Copy(r, res->sprite, 200, 170, 64, 64);
    SDL_SetTextureBlendMode(res->sprite, SDL_BLENDMODE_BLEND);
}

static void SceneCopyTinted(SDL_Renderer *r, Resources *res)
{
    Background(r);
    SDL_SetTextureBlendMode(res->sprite, SDL_BLENDMODE_BLEND);
    SDL_SetTextureColorMod(res->sprite, 255, 128, 64);
    SDL_SetTextureAlphaMod(res->sprite, 160);
    Copy(r, res->sprite, 20, 20, 64, 64);
    SDL_SetTextureColorMod(res->opaque, 100, 200, 255);
    SDL_SetTextureBlendMode(res->opaque, SDL_BLENDMODE_NONE);
    Copy(r, res->opaque, 120, 20, 64, 64);
    SDL_SetTextureColorMod(res->sprite, 255, 255, 255);
    SDL_SetTextureAlphaMod(res->sprite, 255);
    SDL_SetTextureColorMod(res->opaque, 255, 255, 255);
}

static void SceneCopyRGB888Blended(SDL_Renderer *r, Resources *res)
{
    Background(r);
    /* An RGB888 texture is opaque even when blended */
    SDL_SetTextureBlendMode(res->opaque, SDL_BLENDMODE_BLEND);
    Copy(r, res->opaque, 20, 20, 64, 64);
    SDL_SetTextureBlendMode(res->opaque, SDL_BLENDMODE_NONE);
}

static void SceneCopyScaledNearest(SDL_Renderer *r, Resources *res)
{
    Background(r);
    SDL_SetTextureScaleMode(res->small, SDL_ScaleModeNearest);
    SDL_SetTextureBlendMode(res->small, SDL_BLENDMODE_NONE);
    Copy(r, res->small, 10, 10, 64, 64);   /* 8x */
    Copy(r, res->small, 100, 10, 128, 32); /* uneven */
    SDL_SetTextureBlendMode(res->small, SDL_BLENDMODE_BLEND);
    Copy(r, res->small, 10, 100, 96, 96);
    SDL_SetTextureScaleMode(res->sprite, SDL_ScaleModeNearest);
    SDL_SetTextureBlendMode(res->sprite, SDL_BLENDMODE_BLEND);
    Copy(r, res->sprite, 150, 100, 128, 128);
}

static void SceneCopyFlipped(SDL_Renderer *r, Resources *res)
{
    SDL_Rect dst;
    Background(r);
    SDL_SetTextureBlendMode(res->opaque, SDL_BLENDMODE_NONE);
    dst.x = 10;
    dst.y = 10;
    dst.w = dst.h = 64;
    SDL_RenderCopyEx(r, res->opaque, NULL, &dst, 0.0, NULL, SDL_FLIP_HORIZONTAL);
    dst.x = 100;
    SDL_RenderCopyEx(r, res->opaque, NULL, &dst, 0.0, NULL, SDL_FLIP_VERTICAL);
    dst.x = 190;
    SDL_RenderCopyEx(r, res->opaque, NULL, &dst, 90.0, NULL, SDL_FLIP_NONE);
    dst.x = 100;
    dst.y = 120;
    SDL_RenderCopyEx(r, res->opaque, NULL, &dst, 180.0, NULL, SDL_FLIP_NONE);
}

static void SceneGeometry(SDL_Renderer *r, Resources *res)
{
    SDL_Vertex v[6];
    int i;
    Background(r);
    SDL_zeroa(v);
    v[0].position.x = 20;
    v[0].position.y = 20;
    v[0].color.r = 255;
    v[1].position.x = 300;
    v[1].position.y = 40;
    v[1].color.g = 255;
    v[2].position.x = 60;
    v[2].position.y = 220;
    v[2].color.b = 255;
    for (i = 0; i < 3; ++i) {
        v[i].color.a = 255;
    }
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
    SDL_RenderGeometry(r, NULL, v, 3, NULL, 0);
}

static void SceneViewportClip(SDL_Renderer *r, Resources *res)
{
    SDL_Rect vp, clip;
    Background(r);
    vp.x = 40;
    vp.y = 30;
    vp.w = 200;
    vp.h = 150;
    SDL_RenderSetViewport(r, &vp);
    Rect(r, 0, 0, 1000, 1000, 255, 0, 0, 255, SDL_BLENDMODE_NONE); /* fills just the viewport */
    clip.x = 20;
    clip.y = 20;
    clip.w = 100;
    clip.h = 60;
    SDL_RenderSetClipRect(r, &clip);
    Rect(r, 0, 0, 1000, 1000, 0, 255, 0, 255, SDL_BLENDMODE_NONE); /* fills just the clip rect */
    SDL_SetTextureBlendMode(res->sprite, SDL_BLENDMODE_BLEND);
    Copy(r, res->sprite, 90, 50, 64, 64);
    SDL_RenderSetClipRect(r, NULL);
    SDL_RenderSetViewport(r, NULL);
}

static void SceneRenderTarget(SDL_Renderer *r, Resources *res)
{
    Background(r);
    SDL_SetRenderTarget(r, res->target);
    SDL_SetRenderDrawColor(r, 0, 0, 0, 0);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
    SDL_RenderClear(r);
    Rect(r, 10, 10, 50, 30, 255, 0, 0, 255, SDL_BLENDMODE_NONE);
    Rect(r, 40, 30, 50, 40, 0, 0, 255, 128, SDL_BLENDMODE_NONE);
    SDL_SetTextureBlendMode(res->sprite, SDL_BLENDMODE_BLEND);
    Copy(r, res->sprite, 50, 0, 64, 64);
    SDL_SetRenderTarget(r, NULL);

    SDL_SetTextureBlendMode(res->target, SDL_BLENDMODE_NONE);
    Copy(r, res->target, 10, 10, 100, 80);
    SDL_SetTextureBlendMode(res->target, SDL_BLENDMODE_BLEND);
    Copy(r, res->target, 150, 10, 100, 80);
    SDL_SetTextureScaleMode(res->target, SDL_ScaleModeNearest);
    Copy(r, res->target, 10, 100, 200, 120);
}

static void FillStreaming(SDL_Texture *t, Uint32 color)
{
    void *pixels;
    int pitch, x, y;
    if (SDL_LockTexture(t, NULL, &pixels, &pitch) == 0) {
        for (y = 0; y < 32; ++y) {
            Uint32 *row = (Uint32 *)((Uint8 *)pixels + y * pitch);
            for (x = 0; x < 32; ++x) {
                row[x] = (x == y) ? 0xFFFFFFFF : color;
            }
        }
        SDL_UnlockTexture(t);
    }
}

/* More render targets than the PS3 has tile regions, created and destroyed
   every time */
/* Targets drawn to again without a clear after other targets were drawn
   to, a target as large as 1600x1200, drawn to in two parts with the
   screen drawn to in between, the smaller targets drawn to again after it,
   and an update of the target being drawn to */
static void SceneTargetsKept(SDL_Renderer *r, Resources *res)
{
    SDL_Texture *other = SDL_CreateTexture(r, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, 60, 50);
    SDL_Texture *large = SDL_CreateTexture(r, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, 1600, 1200);
    Uint32 pixels[20 * 10];
    SDL_Rect area;
    int i;

    Background(r);
    if (!other || !large) {
        SDL_Log("RCMP couldn't create render targets: %s", SDL_GetError());
        return;
    }

    SDL_SetRenderTarget(r, res->target);
    SDL_SetRenderDrawColor(r, 200, 30, 30, 255);
    SDL_RenderClear(r);
    Rect(r, 5, 5, 30, 20, 0, 0, 255, 255, SDL_BLENDMODE_NONE);
    SDL_SetRenderTarget(r, NULL);
    Rect(r, 200, 150, 40, 40, 255, 255, 0, 255, SDL_BLENDMODE_NONE);

    SDL_SetRenderTarget(r, other);
    SDL_SetRenderDrawColor(r, 30, 200, 30, 255);
    SDL_RenderClear(r);
    Rect(r, 10, 10, 20, 20, 255, 255, 255, 128, SDL_BLENDMODE_BLEND);

    /* The first target again, without a clear */
    SDL_SetRenderTarget(r, res->target);
    Rect(r, 50, 40, 40, 30, 0, 255, 255, 255, SDL_BLENDMODE_NONE);

    /* An update of the target being drawn to, between draws */
    for (i = 0; i < (int)SDL_arraysize(pixels); ++i) {
        pixels[i] = 0xFF000000 | (Uint32)(i * 0x010203);
    }
    area.x = 70;
    area.y = 5;
    area.w = 20;
    area.h = 10;
    SDL_RenderFlush(r);
    SDL_UpdateTexture(res->target, &area, pixels, 20 * 4);
    Rect(r, 80, 10, 15, 15, 255, 0, 255, 255, SDL_BLENDMODE_NONE);

    /* The large target, in two parts */
    SDL_SetRenderTarget(r, large);
    SDL_SetRenderDrawColor(r, 40, 40, 120, 255);
    SDL_RenderClear(r);
    Rect(r, 1500, 1100, 60, 60, 255, 128, 0, 255, SDL_BLENDMODE_NONE);
    /* Where the smaller targets are in EDRAM, on the Xbox 360 */
    Rect(r, 0, 560, 320, 40, 0, 200, 200, 255, SDL_BLENDMODE_NONE);
    SDL_SetRenderTarget(r, NULL);
    Rect(r, 250, 10, 40, 30, 128, 0, 255, 255, SDL_BLENDMODE_NONE);
    SDL_SetRenderTarget(r, large);
    Rect(r, 1520, 1120, 30, 30, 0, 128, 0, 255, SDL_BLENDMODE_NONE);

    /* The smaller targets again, without a clear, after the large one
       and in between it */
    SDL_SetRenderTarget(r, res->target);
    Rect(r, 5, 55, 20, 20, 255, 255, 255, 255, SDL_BLENDMODE_NONE);
    SDL_SetRenderTarget(r, other);
    Rect(r, 35, 30, 20, 15, 255, 128, 128, 255, SDL_BLENDMODE_NONE);
    SDL_SetRenderTarget(r, large);
    Rect(r, 1490, 1090, 20, 20, 0, 0, 0, 255, SDL_BLENDMODE_NONE);
    SDL_SetRenderTarget(r, NULL);

    SDL_SetTextureBlendMode(res->target, SDL_BLENDMODE_NONE);
    SDL_SetTextureScaleMode(res->target, SDL_ScaleModeNearest);
    Copy(r, res->target, 10, 10, 100, 80);
    SDL_SetTextureBlendMode(other, SDL_BLENDMODE_NONE);
    Copy(r, other, 120, 10, 60, 50);
    {
        SDL_Rect src = { 1480, 1080, 100, 100 };
        SDL_Rect dst = { 10, 120, 100, 100 };
        SDL_Rect src2 = { 0, 550, 200, 60 };
        SDL_Rect dst2 = { 115, 120, 200, 60 };
        SDL_SetTextureBlendMode(large, SDL_BLENDMODE_NONE);
        SDL_RenderCopy(r, large, &src, &dst);
        SDL_RenderCopy(r, large, &src2, &dst2);
    }
    SDL_DestroyTexture(other);
    SDL_DestroyTexture(large);
}

static void SceneManyTargets(SDL_Renderer *r, Resources *res)
{
    SDL_Texture *targets[20];
    int i;

    Background(r);
    for (i = 0; i < (int)SDL_arraysize(targets); ++i) {
        targets[i] = SDL_CreateTexture(r, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, 50 + i, 40);
        if (!targets[i]) {
            SDL_Log("RCMP couldn't create render target %d: %s", i, SDL_GetError());
            continue;
        }
        SDL_SetRenderTarget(r, targets[i]);
        SDL_SetRenderDrawColor(r, (Uint8)(i * 12), 0, (Uint8)(255 - i * 12), 255);
        SDL_RenderClear(r);
        SDL_SetTextureBlendMode(res->sprite, SDL_BLENDMODE_BLEND);
        Copy(r, res->sprite, i, 4, 32, 32);
    }
    SDL_SetRenderTarget(r, NULL);
    for (i = 0; i < (int)SDL_arraysize(targets); ++i) {
        if (targets[i]) {
            Copy(r, targets[i], (i % 5) * 64, (i / 5) * 56, 50 + i, 40);
            SDL_DestroyTexture(targets[i]);
        }
    }
}

static void SceneStreaming(SDL_Renderer *r, Resources *res)
{
    int i;
    static const Uint32 colors[4] = { 0xFFFF0000, 0xFF00FF00, 0xFF0000FF, 0x80FFFF00 };
    Background(r);
    SDL_SetTextureBlendMode(res->streaming, SDL_BLENDMODE_BLEND);
    /* Each copy must show the pixels from the lock just before it */
    for (i = 0; i < 4; ++i) {
        FillStreaming(res->streaming, colors[i]);
        Copy(r, res->streaming, 10 + i * 70, 10, 64, 64);
    }
}

static void SceneUpdate(SDL_Renderer *r, Resources *res)
{
    Uint32 pixels[16 * 16];
    SDL_Rect rect;
    int i, j;
    Background(r);
    SDL_SetTextureBlendMode(res->streaming, SDL_BLENDMODE_NONE);
    FillStreaming(res->streaming, 0xFF808080);
    rect.w = rect.h = 16;
    for (i = 0; i < 6; ++i) {
        for (j = 0; j < 16 * 16; ++j) {
            pixels[j] = 0xFF000000 | ((Uint32)(i * 40) << 16) | ((Uint32)(255 - i * 40) << 8) | (Uint32)(j & 0xFF);
        }
        rect.x = (i % 2) * 16;
        rect.y = (i / 2) % 2 * 16;
        SDL_UpdateTexture(res->streaming, &rect, pixels, 16 * 4);
        Copy(r, res->streaming, 10 + i * 50, 100, 32, 32);
    }
}

static void SceneManySprites(SDL_Renderer *r, Resources *res)
{
    int i;
    Background(r);
    SDL_SetTextureBlendMode(res->sprite, SDL_BLENDMODE_BLEND);
    for (i = 0; i < 300; ++i) {
        Copy(r, res->sprite, (i * 37) % (W - 32) - 16, (i * 53) % (H - 32) - 16, 64, 64);
    }
}

static void SceneFillThenCopy(SDL_Renderer *r, Resources *res)
{
    Background(r);
    Rect(r, 0, 0, 160, 240, 255, 255, 255, 255, SDL_BLENDMODE_NONE);
    SDL_SetTextureBlendMode(res->sprite, SDL_BLENDMODE_NONE);
    Copy(r, res->sprite, 10, 10, 64, 64);
}

static void SceneCopyBlendedOnly(SDL_Renderer *r, Resources *res)
{
    Background(r);
    SDL_SetTextureBlendMode(res->sprite, SDL_BLENDMODE_BLEND);
    Copy(r, res->sprite, 10, 10, 64, 64);
}

/* A static texture with a different colour in each texel, updated in full
   and then in part, drawn scaled up without filtering. Renderers may keep
   static textures in another layout (the PS3's swizzles them when their
   sides are powers of two), so this checks every texel lands in place. */
/* SDL_ConvertPixels() can't make RGB332 (it writes the same value for every
   pixel), so those pixels are mapped one by one */
static void ConvertToFormat(int w, int h, const Uint32 *argb, Uint32 format, void *pixels)
{
    if (format == SDL_PIXELFORMAT_RGB332) {
        SDL_PixelFormat *to = SDL_AllocFormat(format);
        int i;

        for (i = 0; i < w * h; ++i) {
            ((Uint8 *)pixels)[i] = (Uint8)SDL_MapRGB(to, (Uint8)(argb[i] >> 16), (Uint8)(argb[i] >> 8), (Uint8)argb[i]);
        }
        SDL_FreeFormat(to);
    } else {
        SDL_ConvertPixels(w, h, SDL_PIXELFORMAT_ARGB8888, argb, w * 4, format, pixels, w * SDL_BYTESPERPIXEL(format));
    }
}

/* Draws the part of 'w' x 'h' at 'sx', 'sy' of a static texture made as
   DrawStaticTexture() makes it, scaled up; for large textures */
static void DrawStaticTexturePart(SDL_Renderer *r, Uint32 format, int w, int h, const SDL_Rect *src, int x, int y, int scale);

static void DrawStaticTexture(SDL_Renderer *r, Uint32 format, int w, int h, int x, int y, int scale)
{
    SDL_Rect all;

    all.x = 0;
    all.y = 0;
    all.w = w;
    all.h = h;
    DrawStaticTexturePart(r, format, w, h, &all, x, y, scale);
}

static void DrawStaticTexturePart(SDL_Renderer *r, Uint32 format, int w, int h, const SDL_Rect *src, int x, int y, int scale)
{
    SDL_Texture *t = SDL_CreateTexture(r, format, SDL_TEXTUREACCESS_STATIC, w, h);
    Uint32 *argb = (Uint32 *)SDL_malloc((size_t)w * h * 4);
    void *pixels = SDL_malloc((size_t)w * h * 4);
    const int bpp = SDL_BYTESPERPIXEL(format);
    SDL_Rect part;
    int i;

    if (!t || !argb || !pixels) {
        SDL_Log("RCMP static %dx%d texture: %s", w, h, SDL_GetError());
        SDL_DestroyTexture(t);
        SDL_free(argb);
        SDL_free(pixels);
        return;
    }
    for (i = 0; i < w * h; ++i) {
        argb[i] = 0xFF000000 | ((Uint32)(i * 37) & 0xFF) << 16 | ((Uint32)(i * 11 + 64) & 0xFF) << 8 | (Uint32)((i / w) * 29 & 0xFF);
    }
    ConvertToFormat(w, h, argb, format, pixels);
    SDL_UpdateTexture(t, NULL, pixels, w * bpp);

    /* Then an odd part of it in white and grey stripes */
    part.x = w / 3;
    part.y = h / 5;
    part.w = SDL_max(1, w / 2 - 1);
    part.h = SDL_max(1, h / 2 + 1);
    for (i = 0; i < part.w * part.h; ++i) {
        argb[i] = ((i / part.w) & 1) ? 0xFFFFFFFF : 0xFF606060;
    }
    ConvertToFormat(part.w, part.h, argb, format, pixels);
    SDL_UpdateTexture(t, &part, pixels, part.w * bpp);

    SDL_SetTextureScaleMode(t, SDL_ScaleModeNearest);
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_NONE);
    {
        SDL_Rect dst;
        dst.x = x;
        dst.y = y;
        dst.w = src->w * scale;
        dst.h = src->h * scale;
        SDL_RenderCopy(r, t, src, &dst);
    }
    SDL_DestroyTexture(t);
    SDL_free(argb);
    SDL_free(pixels);
}

static void SceneStaticTextures(SDL_Renderer *r, Resources *res)
{
    Background(r);
    DrawStaticTexture(r, SDL_PIXELFORMAT_ARGB8888, 32, 16, 4, 4, 4);
    DrawStaticTexture(r, SDL_PIXELFORMAT_RGB565, 32, 16, 140, 4, 4);
    DrawStaticTexture(r, SDL_PIXELFORMAT_ARGB8888, 64, 64, 4, 74, 2);
    DrawStaticTexture(r, SDL_PIXELFORMAT_ARGB4444, 16, 32, 140, 74, 2);
    DrawStaticTexture(r, SDL_PIXELFORMAT_ARGB8888, 24, 20, 180, 74, 3); /* not powers of two */
    DrawStaticTexture(r, SDL_PIXELFORMAT_ARGB8888, 1, 16, 260, 74, 4);
    DrawStaticTexture(r, SDL_PIXELFORMAT_ARGB8888, 2, 16, 270, 74, 4);
    DrawStaticTexture(r, SDL_PIXELFORMAT_ARGB8888, 4, 8, 284, 74, 4);
    DrawStaticTexture(r, SDL_PIXELFORMAT_ARGB8888, 16, 1, 140, 150, 4);
    DrawStaticTexture(r, SDL_PIXELFORMAT_RGB565, 16, 2, 140, 160, 4);
    DrawStaticTexture(r, SDL_PIXELFORMAT_ARGB8888, 1, 1, 220, 150, 8);
    DrawStaticTexture(r, SDL_PIXELFORMAT_ARGB8888, 8, 4, 240, 150, 4);
    /* Formats SDL2's renderer info has no room for: converted (24 bit, ARGB2101010) or remapped */
    DrawStaticTexture(r, SDL_PIXELFORMAT_RGB24, 24, 10, 4, 206, 3);
    DrawStaticTexture(r, SDL_PIXELFORMAT_ARGB2101010, 16, 8, 90, 206, 3);
    DrawStaticTexture(r, SDL_PIXELFORMAT_BGR565, 32, 8, 150, 206, 3);
    DrawStaticTexture(r, SDL_PIXELFORMAT_RGBA5551, 8, 8, 260, 206, 3);
    (void)res;
}

/* The far ends of the largest textures, in a format the RSX reads and in
   one it can't, and small textures in the formats it can't read with sides
   that are powers of two (drawn into as swizzled surfaces on the PS3) */
/* Render targets a pixel wide or high (drawing into a surface a pixel wide
   used to hang the RSX), drawn into, cleared and drawn scaled up */
static void DrawTinyTarget(SDL_Renderer *r, int w, int h, int x, int y)
{
    SDL_Texture *t = SDL_CreateTexture(r, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, w, h);

    if (!t) {
        SDL_Log("RCMP %dx%d target: %s", w, h, SDL_GetError());
        return;
    }
    SDL_SetRenderTarget(r, t);
    SDL_SetRenderDrawColor(r, 0, 0, 255, 255);
    SDL_RenderClear(r);
    Rect(r, 0, h / 2, w, (h + 1) / 2, 255, 128, 0, 255, SDL_BLENDMODE_NONE);
    SDL_SetRenderTarget(r, NULL);
    SDL_SetTextureScaleMode(t, SDL_ScaleModeNearest);
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_NONE);
    Copy(r, t, x, y, w * 4, h * 4);
    SDL_DestroyTexture(t);
}

static void SceneLargeStaticTextures(SDL_Renderer *r, Resources *res)
{
    SDL_Rect src;

    Background(r);
    DrawTinyTarget(r, 1, 8, 280, 4);
    DrawTinyTarget(r, 2, 8, 288, 4);
    DrawTinyTarget(r, 8, 1, 280, 40);
    DrawTinyTarget(r, 1, 1, 280, 48);
    src.x = 4096 - 48;
    src.y = 0;
    src.w = 48;
    src.h = 16;
    DrawStaticTexturePart(r, SDL_PIXELFORMAT_ARGB8888, 4096, 16, &src, 4, 4, 3);
    DrawStaticTexturePart(r, SDL_PIXELFORMAT_RGB24, 4096, 16, &src, 160, 4, 3);
    src.x = 0;
    src.y = 4096 - 40;
    src.w = 16;
    src.h = 40;
    DrawStaticTexturePart(r, SDL_PIXELFORMAT_ARGB8888, 16, 4096, &src, 4, 60, 3);
    DrawStaticTexturePart(r, SDL_PIXELFORMAT_RGB24, 16, 4096, &src, 60, 60, 3);
    src.x = 2048 - 32;
    src.y = 1024 - 24;
    src.w = 48;
    src.h = 40;
    DrawStaticTexturePart(r, SDL_PIXELFORMAT_RGB24, 2048, 1024, &src, 120, 60, 3);
    DrawStaticTexture(r, SDL_PIXELFORMAT_RGB24, 32, 16, 4, 186, 2);
    DrawStaticTexture(r, SDL_PIXELFORMAT_BGR24, 8, 16, 80, 186, 2);
    DrawStaticTexture(r, SDL_PIXELFORMAT_RGB332, 16, 16, 110, 186, 2);
    DrawStaticTexture(r, SDL_PIXELFORMAT_ARGB2101010, 1, 8, 150, 186, 4);
    DrawStaticTexture(r, SDL_PIXELFORMAT_RGB332, 4, 1, 164, 186, 4);
    DrawStaticTexture(r, SDL_PIXELFORMAT_ARGB2101010, 64, 8, 190, 186, 2);
    DrawStaticTexture(r, SDL_PIXELFORMAT_BGR24, 8, 8, 190, 206, 2);
    (void)res;
}

/* A render target in another format than the renderer draws in, updated
   between draws with a viewport and clip rect set on the screen: the update
   must land in the target, and the screen's state must stay as it was.
   Colours are ones RGB565 keeps exactly, as the software renderer's target
   is RGB565. */
static void SceneTargetUpdateFormat(SDL_Renderer *r, Resources *res)
{
    SDL_Texture *t = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGB565, SDL_TEXTUREACCESS_TARGET, 64, 48);
    Uint16 pixels[40 * 20];
    SDL_Rect viewport, clip, area;
    int i;

    Background(r);
    if (!t) {
        SDL_Log("RCMP RGB565 target: %s", SDL_GetError());
        return;
    }
    for (i = 0; i < 40 * 20; ++i) {
        /* Red, green and blue steps that widen back to what they were */
        pixels[i] = (Uint16)((((i % 40) & 31) << 11) | (((i / 40) * 3 & 63) << 5) | ((i * 7) & 31));
    }

    SDL_SetRenderTarget(r, t);
    SDL_SetRenderDrawColor(r, 0x84, 0x82, 0x84, 255);
    SDL_RenderClear(r);
    Rect(r, 4, 4, 30, 20, 255, 0, 0, 255, SDL_BLENDMODE_NONE);
    SDL_SetRenderTarget(r, NULL);

    viewport.x = 20;
    viewport.y = 30;
    viewport.w = 260;
    viewport.h = 180;
    clip.x = 10;
    clip.y = 10;
    clip.w = 200;
    clip.h = 150;
    SDL_RenderSetViewport(r, &viewport);
    SDL_RenderSetClipRect(r, &clip);
    Rect(r, 0, 0, 120, 40, 0, 0, 255, 255, SDL_BLENDMODE_NONE);

    area.x = 12;
    area.y = 20;
    area.w = 40;
    area.h = 20;
    SDL_UpdateTexture(t, &area, pixels, 40 * 2);

    /* Still in the viewport and clipped */
    Rect(r, 100, 100, 200, 100, 0, 255, 0, 255, SDL_BLENDMODE_NONE);
    SDL_SetTextureScaleMode(t, SDL_ScaleModeNearest);
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_NONE);
    Copy(r, t, 30, 50, 128, 96);
    SDL_RenderSetClipRect(r, NULL);
    SDL_RenderSetViewport(r, NULL);
    SDL_DestroyTexture(t);
    (void)res;
}

static const Scene scenes[] = {
    { "clear", SceneClear, 0.0 },
    { "fill opaque", SceneFillOpaque, 0.0 },
    { "fill blended", SceneFillBlended, 0.0 },
    { "points", ScenePoints, 0.0 },
    { "lines", SceneLines, 1.0 },
    { "copy opaque", SceneCopyOpaque, 0.0 },
    { "copy blended", SceneCopyBlended, 0.5 },
    { "copy tinted", SceneCopyTinted, 0.5 },
    { "copy rgb888 blended", SceneCopyRGB888Blended, 0.0 },
    { "copy scaled nearest", SceneCopyScaledNearest, 1.0 },
    { "copy flipped/rotated", SceneCopyFlipped, 1.0 },
    { "geometry", SceneGeometry, 2.0 },
    { "viewport and clip", SceneViewportClip, 0.5 },
    { "render target", SceneRenderTarget, 0.5 },
    { "streaming lock", SceneStreaming, 0.0 },
    { "update texture", SceneUpdate, 0.0 },
    { "many sprites", SceneManySprites, 1.0 },
    { "fill then copy", SceneFillThenCopy, 0.0 },
    { "copy blended only", SceneCopyBlendedOnly, 0.5 },
    { "many render targets", SceneManyTargets, 0.5 },
    { "targets kept", SceneTargetsKept, 0.0 },
    { "static textures", SceneStaticTextures, 0.0 },
    { "target updated in another format", SceneTargetUpdateFormat, 0.0 },
    { "large static textures", SceneLargeStaticTextures, 0.0 },
};

static int ChannelDiff(Uint32 a, Uint32 b)
{
    int shift, max = 0;
    for (shift = 0; shift < 24; shift += 8) { /* alpha of the screen doesn't matter */
        int d = (int)((a >> shift) & 0xFF) - (int)((b >> shift) & 0xFF);
        if (d < 0) {
            d = -d;
        }
        if (d > max) {
            max = d;
        }
    }
    return max;
}

/* One letter per color: black, red, green, yellow, blue, magenta, cyan, white */
static char ColorLetter(Uint32 c)
{
    static const char letters[] = "KRGYBMCW";
    const int r = ((c >> 16) & 0xFF) >= 128, g = ((c >> 8) & 0xFF) >= 128, b = (c & 0xFF) >= 128;
    return letters[r | (g << 1) | (b << 2)];
}

/* Logs a coarse picture of what was drawn and what was expected */
static void LogMaps(const Uint32 *got, const SDL_Surface *expected)
{
    char line[2 * (W / 10) + 8];
    int x, y;
    for (y = 5; y < H; y += 10) {
        char *p = line;
        for (x = 5; x < W; x += 10) {
            *p++ = ColorLetter(got[y * W + x]);
        }
        *p++ = ' ';
        *p++ = '|';
        *p++ = ' ';
        for (x = 5; x < W; x += 10) {
            *p++ = ColorLetter(*(const Uint32 *)((const Uint8 *)expected->pixels + y * expected->pitch + x * 4));
        }
        *p = 0;
        SDL_Log("RCMP   %s", line);
    }
}

int main(int argc, char *argv[])
{
    SDL_Window *window;
    SDL_Renderer *renderer, *soft;
    SDL_Surface *soft_surface;
    Uint32 *got;
    Resources res, soft_res;
    int failures = 0;
    size_t i;

    SDL_LogSetPriority(SDL_LOG_CATEGORY_APPLICATION, SDL_LOG_PRIORITY_INFO);
    if (SDL_Init(SDL_INIT_VIDEO) < 0) {
        SDL_Log("RCMP SDL_Init failed: %s", SDL_GetError());
        return 1;
    }
    window = SDL_CreateWindow("rendercompare", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, 1280, 720, 0);
    renderer = window ? SDL_CreateRenderer(window, -1, SDL_RENDERER_PRESENTVSYNC) : NULL;
    soft_surface = SDL_CreateRGBSurfaceWithFormat(0, W, H, 32, SDL_PIXELFORMAT_ARGB8888);
    soft = soft_surface ? SDL_CreateSoftwareRenderer(soft_surface) : NULL;
    got = (Uint32 *)SDL_malloc(W * H * 4);
    if (!renderer || !soft || !got) {
        SDL_Log("RCMP setup failed: %s", SDL_GetError());
        return 1;
    }
    {
        SDL_RendererInfo info;
        SDL_GetRendererInfo(renderer, &info);
        SDL_Log("RCMP renderer %s", info.name);
    }
    if (CreateResources(renderer, &res) < 0 || CreateResources(soft, &soft_res) < 0) {
        return 1;
    }

    for (i = 0; i < SDL_arraysize(scenes); ++i) {
        const Scene *scene = &scenes[i];
        char index[8];
        SDL_Rect area;
        SDL_Event event;
        int x, y, bad = 0, max_diff = 0, bad_x = -1, bad_y = -1;
        Uint32 bad_got = 0, bad_exp = 0;
        double percent;

        while (SDL_PollEvent(&event)) {
        }

        /* Optional argument: the scenes to run, as a comma separated list of indices */
        SDL_snprintf(index, sizeof(index), ",%d,", (int)i);
        if (argc > 1 && !SDL_strstr(argv[1], index)) {
            continue;
        }

        scene->draw(soft, &soft_res);
        SDL_RenderFlush(soft);

        /* Draw twice, so state left over from the last scene shows up too */
        scene->draw(renderer, &res);
        SDL_RenderPresent(renderer);
        scene->draw(renderer, &res);

        area.x = area.y = 0;
        area.w = W;
        area.h = H;
        if (SDL_RenderReadPixels(renderer, &area, SDL_PIXELFORMAT_ARGB8888, got, W * 4) < 0) {
            SDL_Log("RCMP FAIL %-24s couldn't read pixels: %s", scene->name, SDL_GetError());
            ++failures;
            continue;
        }
        SDL_RenderPresent(renderer);

        for (y = 0; y < H; ++y) {
            const Uint32 *exp_row = (const Uint32 *)((const Uint8 *)soft_surface->pixels + y * soft_surface->pitch);
            for (x = 0; x < W; ++x) {
                const int d = ChannelDiff(got[y * W + x], exp_row[x]);
                if (d > TOLERANCE) {
                    if (bad_x < 0) {
                        bad_x = x;
                        bad_y = y;
                        bad_got = got[y * W + x];
                        bad_exp = exp_row[x];
                    }
                    ++bad;
                }
                if (d > max_diff) {
                    max_diff = d;
                }
            }
        }
        percent = bad * 100.0 / (W * H);
        if (percent > scene->allowed_percent) {
            ++failures;
        }
        if (percent > scene->allowed_percent && argc > 1) {
            LogMaps(got, soft_surface);
        }
        SDL_Log("RCMP %s %-24s %6d px differ (%5.2f%%, allowed %.1f%%), max diff %3d, first at (%d,%d) got %08X expected %08X",
                (percent > scene->allowed_percent) ? "FAIL" : "PASS", scene->name, bad, percent, scene->allowed_percent,
                max_diff, bad_x, bad_y, (unsigned)bad_got, (unsigned)bad_exp);
    }

    SDL_Log("RCMP %d of %d scenes failed", failures, (int)SDL_arraysize(scenes));
    DestroyResources(&res);
    DestroyResources(&soft_res);
    SDL_DestroyRenderer(soft);
    SDL_FreeSurface(soft_surface);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_free(got);
    SDL_Log("RCMP done");
    SDL_Quit();
    return 0;
}
