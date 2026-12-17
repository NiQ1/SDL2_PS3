/*
  Memory copy benchmark for the PS3 renderer.

  Uploading a texture starts with the CPU copying its pixels into main
  memory the RSX can read. This times ways of copying a 1920x1080 32 bit
  image (about 8 MB, much more than the cache) into such memory: the C
  library's memcpy, whole and row by row like SDL_UpdateTexture(), and
  copies with VMX loads and stores, with and without zeroing each cache line
  of the destination first so it isn't read from memory before being
  overwritten, and copies by 1 to 6 SPUs with DMA. Then it times some of
  them again with an idle SPURS instance, to see whether one costs memory
  bandwidth while it has no work. Needs no input and quits when done; results go to the log. spucopy_spu.h is made by build_spu.bat
  from spucopy.spu.c.

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from the
  use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely.
*/
#include "SDL.h"
#include "SDL_system.h"

#include <altivec.h>
#include <cell/gcm.h>
#include <cell/spurs.h>
#include <ppu_intrinsics.h>
#include <stdlib.h>
#include <string.h>
#include <sys/spu_image.h>
#include <sys/spu_initialize.h>
#include <sys/spu_thread.h>
#include <sys/spu_thread_group.h>

#include "spucopy_spu.h"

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

/* The CPU copy speed in GB/s, the best of a few runs, so other activity
   shows less than any steady cost */
static double MeasureQuiet(CopyFunc copy, void *dst, const void *src)
{
    double best = 0.0;
    int run, i;

    for (run = 0; run < 3; ++run) {
        const Uint64 start = SDL_GetPerformanceCounter();
        double ms;

        for (i = 0; i < REPEATS; ++i) {
            copy(dst, src, SIZE);
        }
        ms = (double)(SDL_GetPerformanceCounter() - start) * 1000.0 / (double)SDL_GetPerformanceFrequency() / REPEATS;
        if (SIZE / (ms / 1000.0) / 1e9 > best) {
            best = SIZE / (ms / 1000.0) / 1e9;
        }
    }
    return best;
}

/* Must match spucopy.spu.c */
typedef struct
{
    Uint64 src;
    Uint64 dst;
    Uint32 size;
    Uint32 threads;
    Uint32 pad[26];
} CopyRequest;

typedef struct
{
    volatile Uint32 done;
    Uint32 pad[31];
} CopyDone;

#define MAX_SPUS 6

static CopyRequest spu_request __attribute__((aligned(128)));
static CopyDone spu_done[MAX_SPUS] __attribute__((aligned(128)));

/* Copies with a group of SPU threads that stay started between copies */
static void MeasureSPU(int spus, void *dst, const void *src)
{
    sys_spu_thread_group_t group;
    sys_spu_thread_group_attribute_t group_attr;
    sys_spu_thread_attribute_t thread_attr;
    sys_spu_thread_t threads[MAX_SPUS];
    sys_spu_image_t image;
    Uint32 number = 0;
    Uint64 start, total = 0, worst = 0;
    int i, r, cause, status;

    if (sys_spu_image_import(&image, spucopy_spu_elf, SYS_SPU_IMAGE_PROTECT) != CELL_OK) {
        SDL_Log("BENCH couldn't load the SPU program");
        return;
    }
    sys_spu_thread_group_attribute_initialize(group_attr);
    sys_spu_thread_group_attribute_name(group_attr, "benchcopy");
    if (sys_spu_thread_group_create(&group, spus, 100, &group_attr) != CELL_OK) {
        SDL_Log("BENCH couldn't create an SPU thread group of %d", spus);
        sys_spu_image_close(&image);
        return;
    }
    sys_spu_thread_attribute_initialize(thread_attr);
    sys_spu_thread_attribute_name(thread_attr, "benchcopy");
    for (i = 0; i < spus; ++i) {
        sys_spu_thread_argument_t args;
        spu_done[i].done = 0;
        args.arg1 = (Uint64)(uintptr_t)&spu_request;
        args.arg2 = (Uint64)(uintptr_t)&spu_done[i];
        args.arg3 = (Uint64)i;
        args.arg4 = 0;
        if (sys_spu_thread_initialize(&threads[i], group, i, &image, &thread_attr, &args) != CELL_OK) {
            SDL_Log("BENCH couldn't create SPU thread %d", i);
            return;
        }
    }
    sys_spu_thread_group_start(group);

    spu_request.src = (Uint64)(uintptr_t)src;
    spu_request.dst = (Uint64)(uintptr_t)dst;
    spu_request.size = SIZE;
    spu_request.threads = (Uint32)spus;
    memset(dst, 0, SIZE);

    for (r = 0; r <= REPEATS; ++r) {
        Uint64 t;
        ++number;
        start = SDL_GetPerformanceCounter();
        __lwsync(); /* the request is in memory before the SPUs read it */
        for (i = 0; i < spus; ++i) {
            sys_spu_thread_write_snr(threads[i], 0, number);
        }
        for (i = 0; i < spus; ++i) {
            while (spu_done[i].done != number) {
            }
        }
        t = SDL_GetPerformanceCounter() - start;
        if (r == 0) {
            if (memcmp(dst, src, SIZE) != 0) {
                SDL_Log("BENCH SPU copy with %d SPUs: WRONG RESULT", spus);
                break;
            }
            continue; /* warm up */
        }
        total += t;
        if (t > worst) {
            worst = t;
        }
    }
    if (r > REPEATS) {
        const double ms = (double)total * 1000.0 / (double)SDL_GetPerformanceFrequency() / REPEATS;
        SDL_Log("BENCH %d SPU%s, DMA into RSX mapped memory              %6.2f ms per 1080p image, %5.2f GB/s (worst %.2f ms)",
                spus, spus > 1 ? "s" : " ", ms, SIZE / (ms / 1000.0) / 1e9,
                (double)worst * 1000.0 / (double)SDL_GetPerformanceFrequency());
    }

    for (i = 0; i < spus; ++i) {
        sys_spu_thread_write_snr(threads[i], 0, 0); /* quit */
    }
    sys_spu_thread_group_join(group, &cause, &status);
    sys_spu_thread_group_destroy(group);
    sys_spu_image_close(&image);
}

/* A SPURS instance of its own, set up like SDL's but with more SPUs */
static CellSpurs *CreateSPURS(int spus)
{
    CellSpurs *spurs = (CellSpurs *)memalign(CELL_SPURS_ALIGN, sizeof(CellSpurs));
    CellSpursAttribute attr;

    if (!spurs) {
        return NULL;
    }
    if (cellSpursAttributeInitialize(&attr, spus, 100, 1000, false) != CELL_OK ||
        cellSpursAttributeSetNamePrefix(&attr, "bench", 5) != CELL_OK ||
        cellSpursInitializeWithAttribute(spurs, &attr) != CELL_OK) {
        free(spurs);
        return NULL;
    }
    return spurs;
}

/* Times copies by the CPU and by 4 SPUs: the SPU copies are always done by
   4, so that up to 2 SPUs are free for SPURS */
static void MeasureIdle(const char *state, Uint8 *mapped, Uint8 *plain, const Uint8 *src)
{
    SDL_Log("BENCH idle: %-35s VMX into RSX memory %5.2f GB/s, VMX %5.2f GB/s, memcpy %5.2f GB/s",
            state, MeasureQuiet(CopyVMXZero, mapped, src), MeasureQuiet(CopyVMXZero, plain, src),
            MeasureQuiet(CopyMemcpy, plain, src));
    MeasureSPU(4, mapped, src);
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

    if (sys_spu_initialize(MAX_SPUS, 0) != CELL_OK) {
        SDL_Log("BENCH sys_spu_initialize() failed, SPUs may be in use already");
    }
    MeasureSPU(1, mapped, src);
    MeasureSPU(2, mapped, src);
    MeasureSPU(4, mapped, src);
    MeasureSPU(6, mapped, src);

    {
        CellSpurs *spurs;

        MeasureIdle("no SPURS", mapped, plain, src);
        if (SDL_PS3AcquireSPURS()) {
            MeasureIdle("SDL's SPURS (1 SPU), no work", mapped, plain, src);
            SDL_PS3ReleaseSPURS();
        } else {
            SDL_Log("BENCH couldn't create SDL's SPURS: %s", SDL_GetError());
        }
        MeasureIdle("no SPURS", mapped, plain, src);
        spurs = CreateSPURS(2);
        if (spurs) {
            MeasureIdle("SPURS with 2 SPUs, no work", mapped, plain, src);
            cellSpursFinalize(spurs);
            free(spurs);
        } else {
            SDL_Log("BENCH couldn't create a SPURS instance of 2 SPUs");
        }
        MeasureIdle("no SPURS", mapped, plain, src);

        /* Mixing once starts SDL's audio task, which then waits for work
           until SDL_Quit() */
        SDL_MixAudioFormat(plain, plain + SIZE / 2, AUDIO_S16SYS, 4096, SDL_MIX_MAXVOLUME);
        MeasureIdle("SDL's SPURS, audio task waiting", mapped, plain, src);
    }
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
