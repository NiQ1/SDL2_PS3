/*
  Memory copy benchmark for the PS3 renderer.

  Uploading a texture starts with the CPU copying its pixels into main
  memory the RSX can read. This times ways of copying a 1920x1080 32 bit
  image (about 8 MB, much more than the cache) into such memory: the C
  library's memcpy, whole and row by row like SDL_UpdateTexture(), and
  copies with VMX loads and stores, with and without zeroing each cache line
  of the destination first so it isn't read from memory before being
  overwritten. Needs no input and quits when done; results go to the log.

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from the
  use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely.
*/
#include "SDL.h"

#include <altivec.h>
#include <cell/gcm.h>
#include <ppu_intrinsics.h>
#include <stdlib.h>
#include <string.h>

#define IMAGE_W    1920
#define IMAGE_H    1080
#define ROW_BYTES  (IMAGE_W * 4)
#define SIZE       (ROW_BYTES * IMAGE_H)
#define MAP_SIZE   (9 * 1024 * 1024) /* a multiple of the 1 MB mapping page */
#define REPEATS    20
#define CACHE_LINE 128
#define PREFETCH   (4 * CACHE_LINE)

typedef void (*CopyFunc)(void *dst, const void *src, size_t len);

static void CopyMemcpy(void *dst, const void *src, size_t len)
{
    memcpy(dst, src, len);
}

static void CopyMemcpyRows(void *dst, const void *src, size_t len)
{
    Uint8 *d = (Uint8 *)dst;
    const Uint8 *s = (const Uint8 *)src;
    size_t i;

    for (i = 0; i < len / ROW_BYTES; ++i) {
        SDL_memcpy(d, s, ROW_BYTES);
        d += ROW_BYTES;
        s += ROW_BYTES;
    }
}

/* Both pointers 128 byte aligned, len a multiple of 128 */
static void CopyVMX(void *dst, const void *src, size_t len)
{
    vector unsigned char *d = (vector unsigned char *)dst;
    const vector unsigned char *s = (const vector unsigned char *)src;
    size_t i;

    for (i = 0; i < len; i += CACHE_LINE, d += 8, s += 8) {
        const vector unsigned char v0 = s[0], v1 = s[1], v2 = s[2], v3 = s[3];
        const vector unsigned char v4 = s[4], v5 = s[5], v6 = s[6], v7 = s[7];
        d[0] = v0; d[1] = v1; d[2] = v2; d[3] = v3;
        d[4] = v4; d[5] = v5; d[6] = v6; d[7] = v7;
    }
}

/* Like CopyVMX, but prefetches the source and zeroes each destination line
   in the cache first, so it's never read from memory */
static void CopyVMXZero(void *dst, const void *src, size_t len)
{
    vector unsigned char *d = (vector unsigned char *)dst;
    const vector unsigned char *s = (const vector unsigned char *)src;
    size_t i;

    for (i = 0; i < len; i += CACHE_LINE, d += 8, s += 8) {
        __dcbt((const Uint8 *)s + PREFETCH);
        __dcbz(d);
        {
            const vector unsigned char v0 = s[0], v1 = s[1], v2 = s[2], v3 = s[3];
            const vector unsigned char v4 = s[4], v5 = s[5], v6 = s[6], v7 = s[7];
            d[0] = v0; d[1] = v1; d[2] = v2; d[3] = v3;
            d[4] = v4; d[5] = v5; d[6] = v6; d[7] = v7;
        }
    }
}

static void Measure(const char *name, CopyFunc copy, void *dst, const void *src)
{
    Uint64 start, total;
    double ms;
    int i;

    copy(dst, src, SIZE); /* warm up */
    if (memcmp(dst, src, SIZE) != 0) {
        SDL_Log("BENCH %-44s WRONG RESULT", name);
        return;
    }
    start = SDL_GetPerformanceCounter();
    for (i = 0; i < REPEATS; ++i) {
        copy(dst, src, SIZE);
    }
    total = SDL_GetPerformanceCounter() - start;
    ms = (double)total * 1000.0 / (double)SDL_GetPerformanceFrequency() / REPEATS;
    SDL_Log("BENCH %-44s %6.2f ms per 1080p image, %5.2f GB/s", name, ms, SIZE / (ms / 1000.0) / 1e9);
}

int main(int argc, char *argv[])
{
    SDL_Window *window;
    SDL_Renderer *renderer;
    Uint8 *src, *plain, *mapped;
    Uint32 offset;
    size_t i;

    (void)argc;
    (void)argv;

    /* The renderer sets up the RSX, which mapping memory needs */
    if (SDL_Init(SDL_INIT_VIDEO) < 0) {
        SDL_Log("BENCH SDL_Init failed: %s", SDL_GetError());
        return 1;
    }
    window = SDL_CreateWindow("benchcopy", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, 1280, 720, 0);
    renderer = window ? SDL_CreateRenderer(window, -1, 0) : NULL;
    if (!renderer) {
        SDL_Log("BENCH setup failed: %s", SDL_GetError());
        return 1;
    }

    src = (Uint8 *)memalign(CACHE_LINE, SIZE);
    plain = (Uint8 *)memalign(CACHE_LINE, SIZE);
    mapped = (Uint8 *)memalign(1024 * 1024, MAP_SIZE);
    if (!src || !plain || !mapped) {
        SDL_Log("BENCH out of memory");
        return 1;
    }
    if (cellGcmMapMainMemory(mapped, MAP_SIZE, &offset) != CELL_OK) {
        SDL_Log("BENCH couldn't map memory for the RSX");
        return 1;
    }
    for (i = 0; i < SIZE; ++i) {
        src[i] = (Uint8)(i * 7 + (i >> 12));
    }

    SDL_Log("BENCH copying %d bytes, %d times each", SIZE, REPEATS);
    Measure("memcpy into RSX mapped memory", CopyMemcpy, mapped, src);
    Measure("memcpy row by row into RSX mapped memory", CopyMemcpyRows, mapped, src);
    Measure("VMX into RSX mapped memory", CopyVMX, mapped, src);
    Measure("VMX, zeroed lines, into RSX mapped memory", CopyVMXZero, mapped, src);
    Measure("memcpy into ordinary memory", CopyMemcpy, plain, src);
    Measure("VMX, zeroed lines, into ordinary memory", CopyVMXZero, plain, src);
    SDL_Log("BENCH done");

    cellGcmUnmapEaIoAddress(mapped);
    free(mapped);
    free(plain);
    free(src);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
