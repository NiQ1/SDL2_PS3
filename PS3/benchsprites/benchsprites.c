/*
  Sprite benchmark for the console render drivers.

  Measures how long drawing a 1280x720 frame takes with an increasing number
  of sprites of each kind (opaque, alpha blended, scaled, tinted, rotated,
  additive, filled rectangles, geometry, full screen layers, a large
  texture drawn straight and turned, which reads it across its rows), and estimates
  how many fit in a 60 fps frame. The drawing time is measured between two
  one pixel reads, which make the renderer finish everything queued, so it
  isn't rounded to the display refresh and doesn't include presenting. Every
  frame starts with a clear, like a game would. The CPU's share is measured
  too: the time until SDL_RenderFlush() returns, which covers the draw calls
  and turning them into GPU commands, but not waiting for the GPU. Needs no input and quits when
  done; results go to the log. Arguments: "filter" draws scaled textures
  with linear filtering, and "linear" keeps the PS3 renderer from swizzling
  textures, to compare.

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from the
  use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely.
*/
#include "SDL.h"

#define SCREEN_W        1280
#define SCREEN_H        720
#define SPRITE_SIZE     64
#define WARMUP_FRAMES   10
#define TIMED_FRAMES    60
#define MAX_FRAME_MS    40.0
#define MAX_COUNT       32768
#define TARGET_FRAME_MS (1000.0 / 60.0)

typedef enum
{
    DRAW_CLEAR_ONLY,
    DRAW_OPAQUE_COPY,
    DRAW_BLEND_COPY,
    DRAW_BLEND_SCALED_COPY,
    DRAW_BLEND_TINTED_COPY,
    DRAW_BLEND_ROTATED_COPY,
    DRAW_ADD_COPY,
    DRAW_BLEND_FILL_RECT,
    DRAW_COLOR_GEOMETRY,
    DRAW_TEXTURED_GEOMETRY,
    DRAW_OPAQUE_FULLSCREEN,
    DRAW_BLEND_FULLSCREEN,
    DRAW_POINTS,
    DRAW_LINES,
    DRAW_TARGET_ROUND_TRIP,
    DRAW_SCREEN_TARGET,
    DRAW_BIG_STRAIGHT,
    DRAW_BIG_TURNED_45,
    DRAW_BIG_TURNED_90,
    DRAW_BIG_HALF_STRAIGHT,
    DRAW_BIG_HALF_TURNED_90
} DrawKind;

typedef struct
{
    DrawKind kind;
    const char *name;
    int first_count;
} Scenario;

static const Scenario scenarios[] = {
    { DRAW_CLEAR_ONLY, "clear only", 1 },
    { DRAW_OPAQUE_COPY, "opaque copy 64x64", 64 },
    { DRAW_BLEND_COPY, "blended copy 64x64", 16 },
    { DRAW_BLEND_SCALED_COPY, "blended copy 64x64 scaled to 128x128", 16 },
    { DRAW_BLEND_TINTED_COPY, "blended tinted copy 64x64", 16 },
    { DRAW_BLEND_ROTATED_COPY, "blended rotated copy 64x64", 16 },
    { DRAW_ADD_COPY, "additive copy 64x64", 16 },
    { DRAW_BLEND_FILL_RECT, "blended fill rect 64x64", 16 },
    { DRAW_COLOR_GEOMETRY, "colored geometry quad 64x64", 16 },
    { DRAW_TEXTURED_GEOMETRY, "blended textured geometry quad 64x64", 16 },
    { DRAW_OPAQUE_FULLSCREEN, "opaque full screen copy", 1 },
    { DRAW_BLEND_FULLSCREEN, "blended full screen layer", 1 },
    { DRAW_POINTS, "colored point", 256 },
    { DRAW_LINES, "colored line 64 long", 64 },
    { DRAW_TARGET_ROUND_TRIP, "64x64 render target drawn and copied", 1 },
    { DRAW_SCREEN_TARGET, "frame drawn in a screen sized target", 1 },
    { DRAW_BIG_STRAIGHT, "720x720 of a 1024x1024 texture", 1 },
    { DRAW_BIG_TURNED_45, "720x720 of a 1024x1024 texture at 45", 1 },
    { DRAW_BIG_TURNED_90, "720x720 of a 1024x1024 texture at 90", 1 },
    { DRAW_BIG_HALF_STRAIGHT, "1024x1024 texture at half size", 1 },
    { DRAW_BIG_HALF_TURNED_90, "1024x1024 texture at half size at 90", 1 }
};

#define BIG_SIZE  1024
#define BIG_DRAWN 720

typedef struct
{
    float x, y, dx, dy;
    float angle;
    SDL_Color color;
} Sprite;

static Sprite sprites[MAX_COUNT];
static SDL_Vertex *verts;
static Uint32 rng = 12345;

static Uint32 Random(void)
{
    rng = rng * 1103515245 + 12345;
    return rng >> 8;
}

static void InitSprites(void)
{
    int i;

    for (i = 0; i < MAX_COUNT; ++i) {
        sprites[i].x = (float)(Random() % (SCREEN_W - SPRITE_SIZE));
        sprites[i].y = (float)(Random() % (SCREEN_H - SPRITE_SIZE));
        sprites[i].dx = (float)((int)(Random() % 9) - 4);
        sprites[i].dy = (float)((int)(Random() % 9) - 4);
        sprites[i].angle = (float)(Random() % 360);
        sprites[i].color.r = (Uint8)(64 + Random() % 192);
        sprites[i].color.g = (Uint8)(64 + Random() % 192);
        sprites[i].color.b = (Uint8)(64 + Random() % 192);
        sprites[i].color.a = 160;
    }
}

static void MoveSprites(int count)
{
    int i;

    for (i = 0; i < count; ++i) {
        Sprite *s = &sprites[i];
        s->x += s->dx;
        s->y += s->dy;
        if (s->x < 0.0f || s->x > (float)(SCREEN_W - SPRITE_SIZE)) {
            s->dx = -s->dx;
            s->x += 2.0f * s->dx;
        }
        if (s->y < 0.0f || s->y > (float)(SCREEN_H - SPRITE_SIZE)) {
            s->dy = -s->dy;
            s->y += 2.0f * s->dy;
        }
        s->angle += 3.0f;
    }
}

/* A round sprite with soft, partly transparent edges */
static SDL_Texture *CreateSpriteTexture(SDL_Renderer *renderer, SDL_bool opaque)
{
    SDL_Texture *texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, SPRITE_SIZE, SPRITE_SIZE);
    Uint32 pixels[SPRITE_SIZE * SPRITE_SIZE];
    int x, y;

    if (!texture) {
        return NULL;
    }
    for (y = 0; y < SPRITE_SIZE; ++y) {
        for (x = 0; x < SPRITE_SIZE; ++x) {
            const int cx = x - SPRITE_SIZE / 2, cy = y - SPRITE_SIZE / 2;
            const int d2 = cx * cx + cy * cy;
            const int r2 = (SPRITE_SIZE / 2) * (SPRITE_SIZE / 2);
            Uint32 a = (d2 >= r2) ? 0 : (Uint32)(255 - (255 * d2) / r2);
            if (opaque) {
                a = 255;
            }
            pixels[y * SPRITE_SIZE + x] = (a << 24) | ((Uint32)(x * 4) << 16) | ((Uint32)(y * 4) << 8) | 0xC0;
        }
    }
    SDL_UpdateTexture(texture, NULL, pixels, SPRITE_SIZE * 4);
    SDL_SetTextureBlendMode(texture, opaque ? SDL_BLENDMODE_NONE : SDL_BLENDMODE_BLEND);
    return texture;
}

static SDL_Texture *CreateLayerTexture(SDL_Renderer *renderer, SDL_bool opaque)
{
    SDL_Texture *texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, SCREEN_W, SCREEN_H);
    Uint32 *pixels;
    int x, y;

    if (!texture) {
        return NULL;
    }
    pixels = (Uint32 *)SDL_malloc(SCREEN_W * SCREEN_H * 4);
    if (!pixels) {
        SDL_DestroyTexture(texture);
        return NULL;
    }
    for (y = 0; y < SCREEN_H; ++y) {
        for (x = 0; x < SCREEN_W; ++x) {
            const Uint32 a = opaque ? 255 : 96;
            pixels[y * SCREEN_W + x] = (a << 24) | ((Uint32)(x & 0xFF) << 16) | ((Uint32)(y & 0xFF) << 8) | 0x40;
        }
    }
    SDL_UpdateTexture(texture, NULL, pixels, SCREEN_W * 4);
    SDL_free(pixels);
    SDL_SetTextureBlendMode(texture, opaque ? SDL_BLENDMODE_NONE : SDL_BLENDMODE_BLEND);
    return texture;
}

static void SetQuad(SDL_Vertex *v, const Sprite *s)
{
    const float x0 = s->x, y0 = s->y, x1 = s->x + SPRITE_SIZE, y1 = s->y + SPRITE_SIZE;
    int i;

    v[0].position.x = x0; v[0].position.y = y0; v[0].tex_coord.x = 0.0f; v[0].tex_coord.y = 0.0f;
    v[1].position.x = x1; v[1].position.y = y0; v[1].tex_coord.x = 1.0f; v[1].tex_coord.y = 0.0f;
    v[2].position.x = x0; v[2].position.y = y1; v[2].tex_coord.x = 0.0f; v[2].tex_coord.y = 1.0f;
    v[3] = v[1];
    v[4].position.x = x1; v[4].position.y = y1; v[4].tex_coord.x = 1.0f; v[4].tex_coord.y = 1.0f;
    v[5] = v[2];
    for (i = 0; i < 6; ++i) {
        v[i].color = s->color;
    }
}

typedef struct
{
    SDL_Texture *sprite;
    SDL_Texture *opaque_sprite;
    SDL_Texture *layer;
    SDL_Texture *opaque_layer;
    SDL_Texture *target;
    SDL_Texture *screen_target;
    SDL_Texture *big;
} Resources;

static void DrawScene(SDL_Renderer *renderer, const Resources *res, DrawKind kind, int count)
{
    SDL_Rect dst;
    int i;

    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(renderer, 0x10, 0x10, 0x20, 0xFF);
    SDL_RenderClear(renderer);

    dst.w = SPRITE_SIZE;
    dst.h = SPRITE_SIZE;

    switch (kind) {
    case DRAW_CLEAR_ONLY:
        break;
    case DRAW_OPAQUE_COPY:
    case DRAW_BLEND_COPY:
    case DRAW_ADD_COPY:
    {
        SDL_Texture *texture = (kind == DRAW_OPAQUE_COPY) ? res->opaque_sprite : res->sprite;
        SDL_SetTextureBlendMode(texture, (kind == DRAW_OPAQUE_COPY) ? SDL_BLENDMODE_NONE : (kind == DRAW_ADD_COPY) ? SDL_BLENDMODE_ADD : SDL_BLENDMODE_BLEND);
        for (i = 0; i < count; ++i) {
            dst.x = (int)sprites[i].x;
            dst.y = (int)sprites[i].y;
            SDL_RenderCopy(renderer, texture, NULL, &dst);
        }
        SDL_SetTextureBlendMode(res->sprite, SDL_BLENDMODE_BLEND);
        break;
    }
    case DRAW_BLEND_SCALED_COPY:
        dst.w = dst.h = SPRITE_SIZE * 2;
        for (i = 0; i < count; ++i) {
            dst.x = (int)sprites[i].x - SPRITE_SIZE / 2;
            dst.y = (int)sprites[i].y - SPRITE_SIZE / 2;
            SDL_RenderCopy(renderer, res->sprite, NULL, &dst);
        }
        break;
    case DRAW_BLEND_TINTED_COPY:
        for (i = 0; i < count; ++i) {
            dst.x = (int)sprites[i].x;
            dst.y = (int)sprites[i].y;
            SDL_SetTextureColorMod(res->sprite, sprites[i].color.r, sprites[i].color.g, sprites[i].color.b);
            SDL_RenderCopy(renderer, res->sprite, NULL, &dst);
        }
        SDL_SetTextureColorMod(res->sprite, 255, 255, 255);
        break;
    case DRAW_BLEND_ROTATED_COPY:
        for (i = 0; i < count; ++i) {
            dst.x = (int)sprites[i].x;
            dst.y = (int)sprites[i].y;
            SDL_RenderCopyEx(renderer, res->sprite, NULL, &dst, sprites[i].angle, NULL, SDL_FLIP_NONE);
        }
        break;
    case DRAW_BLEND_FILL_RECT:
        SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
        for (i = 0; i < count; ++i) {
            dst.x = (int)sprites[i].x;
            dst.y = (int)sprites[i].y;
            SDL_SetRenderDrawColor(renderer, sprites[i].color.r, sprites[i].color.g, sprites[i].color.b, sprites[i].color.a);
            SDL_RenderFillRect(renderer, &dst);
        }
        break;
    case DRAW_COLOR_GEOMETRY:
    case DRAW_TEXTURED_GEOMETRY:
        for (i = 0; i < count; ++i) {
            SetQuad(&verts[i * 6], &sprites[i]);
        }
        SDL_RenderGeometry(renderer, (kind == DRAW_TEXTURED_GEOMETRY) ? res->sprite : NULL, verts, count * 6, NULL, 0);
        break;
    case DRAW_OPAQUE_FULLSCREEN:
    case DRAW_BLEND_FULLSCREEN:
        for (i = 0; i < count; ++i) {
            SDL_RenderCopy(renderer, (kind == DRAW_OPAQUE_FULLSCREEN) ? res->opaque_layer : res->layer, NULL, NULL);
        }
        break;
    case DRAW_POINTS:
        SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);
        for (i = 0; i < count; ++i) {
            SDL_SetRenderDrawColor(renderer, sprites[i].color.r, sprites[i].color.g, sprites[i].color.b, 255);
            SDL_RenderDrawPoint(renderer, (int)sprites[i].x, (int)sprites[i].y);
        }
        break;
    case DRAW_LINES:
        SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);
        for (i = 0; i < count; ++i) {
            const int x = (int)sprites[i].x, y = (int)sprites[i].y;
            SDL_SetRenderDrawColor(renderer, sprites[i].color.r, sprites[i].color.g, sprites[i].color.b, 255);
            SDL_RenderDrawLine(renderer, x, y, x + ((i & 1) ? SPRITE_SIZE - 1 : 0), y + ((i & 1) ? 0 : SPRITE_SIZE - 1));
        }
        break;
    case DRAW_TARGET_ROUND_TRIP:
        for (i = 0; i < count; ++i) {
            dst.x = (int)sprites[i].x;
            dst.y = (int)sprites[i].y;
            SDL_SetRenderTarget(renderer, res->target);
            SDL_SetRenderDrawColor(renderer, sprites[i].color.r, sprites[i].color.g, sprites[i].color.b, 255);
            SDL_RenderClear(renderer);
            SDL_RenderCopy(renderer, res->sprite, NULL, NULL);
            SDL_SetRenderTarget(renderer, NULL);
            SDL_RenderCopy(renderer, res->target, NULL, &dst);
        }
        break;
    case DRAW_BIG_STRAIGHT:
    case DRAW_BIG_TURNED_45:
    case DRAW_BIG_TURNED_90:
    case DRAW_BIG_HALF_STRAIGHT:
    case DRAW_BIG_HALF_TURNED_90:
    {
        /* Opaque, so it's only reading the texture and writing the screen;
           turned 90 degrees, neighbouring pixels on screen read texels a
           texture row apart */
        const SDL_bool half = (kind == DRAW_BIG_HALF_STRAIGHT || kind == DRAW_BIG_HALF_TURNED_90);
        const double angle = (kind == DRAW_BIG_TURNED_45) ? 45.0 : (kind == DRAW_BIG_TURNED_90 || kind == DRAW_BIG_HALF_TURNED_90) ? 90.0 : 0.0;
        SDL_Rect src;

        src.x = src.y = (BIG_SIZE - BIG_DRAWN) / 2;
        src.w = src.h = BIG_DRAWN;
        dst.w = dst.h = half ? BIG_SIZE / 2 : BIG_DRAWN;
        dst.x = (SCREEN_W - dst.w) / 2;
        dst.y = (SCREEN_H - dst.h) / 2;
        for (i = 0; i < count; ++i) {
            SDL_RenderCopyEx(renderer, res->big, half ? NULL : &src, &dst, angle, NULL, SDL_FLIP_NONE);
        }
        break;
    }
    case DRAW_SCREEN_TARGET:
        /* How many ported games draw: each frame in a target, then scaled
           to the screen; count is the sprites drawn in it */
        SDL_SetRenderTarget(renderer, res->screen_target);
        SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
        SDL_RenderClear(renderer);
        for (i = 0; i < count; ++i) {
            dst.x = (int)sprites[i].x;
            dst.y = (int)sprites[i].y;
            SDL_RenderCopy(renderer, res->sprite, NULL, &dst);
        }
        SDL_SetRenderTarget(renderer, NULL);
        SDL_RenderCopy(renderer, res->screen_target, NULL, NULL);
        break;
    }
}

/* The format of the large texture, from the argument "big=<format>" */
static Uint32 big_format = SDL_PIXELFORMAT_ARGB8888;

/* A large opaque texture with noise, so no two neighbouring texels match */
static SDL_Texture *CreateBigTexture(SDL_Renderer *renderer)
{
    SDL_Texture *texture = SDL_CreateTexture(renderer, big_format, SDL_TEXTUREACCESS_STATIC, BIG_SIZE, BIG_SIZE);
    const int pitch = BIG_SIZE * SDL_BYTESPERPIXEL(big_format);
    Uint32 *pixels;
    void *converted;
    int i;

    if (!texture) {
        return NULL;
    }
    pixels = (Uint32 *)SDL_malloc(BIG_SIZE * BIG_SIZE * 4);
    converted = SDL_malloc(BIG_SIZE * pitch);
    if (!pixels || !converted) {
        SDL_free(pixels);
        SDL_free(converted);
        SDL_DestroyTexture(texture);
        return NULL;
    }
    for (i = 0; i < BIG_SIZE * BIG_SIZE; ++i) {
        pixels[i] = 0xFF000000 | (Random() & 0xFFFFFF);
    }
    SDL_ConvertPixels(BIG_SIZE, BIG_SIZE, SDL_PIXELFORMAT_ARGB8888, pixels, BIG_SIZE * 4, big_format, converted, pitch);
    SDL_UpdateTexture(texture, NULL, converted, pitch);
    SDL_free(pixels);
    SDL_free(converted);
    SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_NONE);
    return texture;
}

/* Makes the renderer execute everything queued and wait for the GPU */
static void FinishDrawing(SDL_Renderer *renderer)
{
    SDL_Rect r;
    Uint32 pixel;

    r.x = r.y = 0;
    r.w = r.h = 1;
    SDL_RenderReadPixels(renderer, &r, SDL_PIXELFORMAT_ARGB8888, &pixel, sizeof(pixel));
}

/* Average drawing time per frame in milliseconds; cpu_ms gets the CPU's share */
static double MeasureFrames(SDL_Renderer *renderer, const Resources *res, DrawKind kind, int count, double *cpu_ms)
{
    Uint64 total = 0, cpu = 0;
    SDL_Event event;
    int frame;

    for (frame = 0; frame < WARMUP_FRAMES + TIMED_FRAMES; ++frame) {
        Uint64 start;

        while (SDL_PollEvent(&event)) {
            /* keep the system event queue serviced */
        }
        MoveSprites(count);

        FinishDrawing(renderer); /* the previous frame's presentation */
        start = SDL_GetPerformanceCounter();
        DrawScene(renderer, res, kind, count);
        SDL_RenderFlush(renderer);
        if (frame >= WARMUP_FRAMES) {
            cpu += SDL_GetPerformanceCounter() - start;
        }
        FinishDrawing(renderer);
        if (frame >= WARMUP_FRAMES) {
            total += SDL_GetPerformanceCounter() - start;
        }

        SDL_RenderPresent(renderer);
    }
    *cpu_ms = (double)cpu * 1000.0 / (double)SDL_GetPerformanceFrequency() / TIMED_FRAMES;
    return (double)total * 1000.0 / (double)SDL_GetPerformanceFrequency() / TIMED_FRAMES;
}

int main(int argc, char *argv[])
{
    SDL_Window *window;
    SDL_Renderer *renderer;
    SDL_RendererInfo info;
    Resources res;
    double clear_ms = 0.0, clear_cpu_ms = 0.0;
    size_t i;

    /* "linear" keeps all textures row by row, without swizzling them on the
       PS3; "filter" filters scaled textures; "big=RGB24" (or another format
       listed below) makes the large texture in that format */
    for (i = 1; i < (size_t)argc; ++i) {
        if (SDL_strcmp(argv[i], "linear") == 0) {
            SDL_SetHint("SDL_PS3_RENDER_SWIZZLE", "0"); /* SDL_HINT_PS3_RENDER_SWIZZLE */
        } else if (SDL_strcmp(argv[i], "filter") == 0) {
            SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");
        } else if (SDL_strncmp(argv[i], "big=", 4) == 0) {
            static const Uint32 formats[] = {
                SDL_PIXELFORMAT_ARGB8888, SDL_PIXELFORMAT_RGB565, SDL_PIXELFORMAT_RGB24,
                SDL_PIXELFORMAT_BGR24, SDL_PIXELFORMAT_RGB332, SDL_PIXELFORMAT_ARGB2101010
            };
            size_t f;

            for (f = 0; f < SDL_arraysize(formats); ++f) {
                /* Names without SDL_PIXELFORMAT_ */
                if (SDL_strcmp(argv[i] + 4, SDL_GetPixelFormatName(formats[f]) + 16) == 0) {
                    big_format = formats[f];
                }
            }
        }
    }

    if (SDL_Init(SDL_INIT_VIDEO) < 0) {
        SDL_Log("SDL_Init failed: %s", SDL_GetError());
        return 1;
    }
    window = SDL_CreateWindow("benchsprites", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, SCREEN_W, SCREEN_H, 0);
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
    SDL_Log("BENCH renderer %s, %s, big texture %s", info.name, (info.flags & SDL_RENDERER_PRESENTVSYNC) ? "vsync on" : "vsync off",
            SDL_GetPixelFormatName(big_format));

    verts = (SDL_Vertex *)SDL_calloc(MAX_COUNT * 6, sizeof(SDL_Vertex));
    res.sprite = CreateSpriteTexture(renderer, SDL_FALSE);
    res.opaque_sprite = CreateSpriteTexture(renderer, SDL_TRUE);
    res.layer = CreateLayerTexture(renderer, SDL_FALSE);
    res.opaque_layer = CreateLayerTexture(renderer, SDL_TRUE);
    res.target = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, SPRITE_SIZE, SPRITE_SIZE);
    res.screen_target = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, SCREEN_W, SCREEN_H);
    res.big = CreateBigTexture(renderer);
    if (!verts || !res.sprite || !res.opaque_sprite || !res.layer || !res.opaque_layer || !res.target || !res.screen_target || !res.big) {
        SDL_Log("Setup failed: %s", SDL_GetError());
        return 1;
    }
    InitSprites();

    for (i = 0; i < SDL_arraysize(scenarios); ++i) {
        const Scenario *sc = &scenarios[i];
        int count = sc->first_count;
        int fit_count = 0;
        double fit_ms = 0.0;
        int over_count = 0;
        double over_ms = 0.0;
        double fit_cpu_ms = 0.0;

        for (;;) {
            double cpu_ms;
            const double ms = MeasureFrames(renderer, &res, sc->kind, count, &cpu_ms);

            SDL_Log("BENCH %-40s count %5d: %7.2f ms/frame drawing, %7.2f ms CPU", sc->name, count, ms, cpu_ms);
            if (sc->kind == DRAW_CLEAR_ONLY) {
                clear_ms = ms;
                clear_cpu_ms = cpu_ms;
                break;
            }
            if (ms <= TARGET_FRAME_MS) {
                fit_count = count;
                fit_ms = ms;
                fit_cpu_ms = cpu_ms;
            } else if (!over_count) {
                over_count = count;
                over_ms = ms;
            }
            if (ms > MAX_FRAME_MS || count * 2 > MAX_COUNT) {
                break;
            }
            count *= 2;
        }

        if (sc->kind != DRAW_CLEAR_ONLY) {
            if (fit_count) {
                SDL_Log("BENCH COST   %-40s %.1f us each, %.2f us of it CPU", sc->name,
                        (fit_ms - clear_ms) * 1000.0 / fit_count, (fit_cpu_ms - clear_cpu_ms) * 1000.0 / fit_count);
            }
            if (over_count && fit_count) {
                /* Interpolate between the last count that fit and the first that didn't */
                const double est = fit_count + (over_count - fit_count) * (TARGET_FRAME_MS - fit_ms) / (over_ms - fit_ms);
                SDL_Log("BENCH RESULT %-40s about %d per 60 fps frame", sc->name, (int)est);
            } else if (over_count) {
                SDL_Log("BENCH RESULT %-40s fewer than %d per 60 fps frame", sc->name, over_count);
            } else {
                SDL_Log("BENCH RESULT %-40s more than %d per 60 fps frame", sc->name, fit_count);
            }
        }
    }
    SDL_Log("BENCH clear only: %.2f ms of each 16.67 ms frame", clear_ms);
    SDL_Log("BENCH done");

    SDL_DestroyTexture(res.sprite);
    SDL_DestroyTexture(res.opaque_sprite);
    SDL_DestroyTexture(res.layer);
    SDL_DestroyTexture(res.opaque_layer);
    SDL_DestroyTexture(res.big);
    SDL_free(verts);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
