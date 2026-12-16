/*
  Simple DirectMedia Layer
  Copyright (C) 1997-2025 Sam Lantinga <slouken@libsdl.org>

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely, subject to the following restrictions:

  1. The origin of this software must not be misrepresented; you must not
     claim that you wrote the original software. If you use this software
     in a product, an acknowledgment in the product documentation would be
     appreciated but is not required.
  2. Altered source versions must be plainly marked as such, and must not be
     misrepresented as being the original software.
  3. This notice may not be removed or altered from any source distribution.
*/
#include "../../SDL_internal.h"

#if defined(SDL_AUDIO_DRIVER_PS3) && defined(SDL_AUDIO_PLATFORM_ACCELERATION)

/* Mixing and resampling on an SPU (see spu/SDL_ps3_spuaudio.spu.c).

   One SPU thread does the jobs, started the first time it's needed. Each job
   is done while the calling thread waits, as the callers expect the work to
   be done when they return; the SPU does it several times faster. Only one
   thread uses the SPU at a time, and the others do their work on the PPU
   meanwhile instead of waiting. */

#include "SDL_audio.h"
#include "SDL_atomic.h"
#include "SDL_hints.h"
#include "../SDL_audio_c.h"
#include "SDL_ps3audio.h"

#include <ppu_intrinsics.h>
#include <stdlib.h>
#include <sys/spu_image.h>
#include <sys/spu_thread.h>
#include <sys/spu_thread_group.h>

#include "SDL_spuaudio_ps3_compiled.h"

#define PS3AUDIO_SPU_PRIORITY   100
#define PS3AUDIO_SPU_MIN_MIX    1024 /* bytes; less is quicker on the PPU */
#define PS3AUDIO_SPU_MIN_FRAMES 128  /* resampled frames; less is quicker on the PPU */
#define PS3AUDIO_SPU_MAX_CHANS  8
#define PS3AUDIO_SPU_MAX_PHASES 1024 /* see the SPU program */

#define PS3AUDIO_JOB_MIX      1
#define PS3AUDIO_JOB_RESAMPLE 2

/* Must match the SPU program */
typedef struct
{
    Uint32 job;
    Uint32 is_float;
    Uint64 src;
    Uint64 dst;
    Uint32 len;
    Sint32 volume;
    Uint64 lpadding;
    Uint64 rpadding;
    Uint32 chans;
    Uint32 inrate;
    Uint32 outrate;
    Uint32 inframes;
    Uint32 outframes;
    Uint32 pad[15];
} PS3AUDIO_SPUJob;

typedef struct
{
    volatile Uint32 done;
    Uint32 pad[31];
} PS3AUDIO_SPUDone;

/* The SPU reads and writes them whole, in 16 byte blocks */
SDL_COMPILE_TIME_ASSERT(PS3AUDIO_SPUJob_size, sizeof(PS3AUDIO_SPUJob) == 128);
SDL_COMPILE_TIME_ASSERT(PS3AUDIO_SPUDone_size, sizeof(PS3AUDIO_SPUDone) == 128);

typedef enum
{
    PS3AUDIO_SPU_NOT_STARTED,
    PS3AUDIO_SPU_RUNNING,
    PS3AUDIO_SPU_FAILED /* couldn't start */
} PS3AUDIO_SPUState;

static SDL_SpinLock spu_lock; /* held by the thread using the SPU */
static PS3AUDIO_SPUState spu_state;
static PS3AUDIO_SPUJob *spu_job;
static PS3AUDIO_SPUDone *spu_done;
static sys_spu_image_t spu_image;
static sys_spu_thread_group_t spu_group;
static sys_spu_thread_t spu_thread;
static Uint32 spu_number;

static void PS3AUDIO_StopSPU(void)
{
    if (spu_state == PS3AUDIO_SPU_RUNNING && spu_job) {
        int cause, status;

        sys_spu_thread_write_snr(spu_thread, 0, 0); /* quit */
        sys_spu_thread_group_join(spu_group, &cause, &status);
        sys_spu_thread_group_destroy(spu_group);
        sys_spu_image_close(&spu_image);
    }
    free(spu_job);
    free(spu_done);
    spu_job = NULL;
    spu_done = NULL;
}

static PS3AUDIO_SPUState PS3AUDIO_StartSPU(void)
{
    sys_spu_thread_group_attribute_t group_attr;
    sys_spu_thread_attribute_t thread_attr;
    sys_spu_thread_argument_t args;

    spu_job = (PS3AUDIO_SPUJob *)memalign(128, sizeof(PS3AUDIO_SPUJob));
    spu_done = (PS3AUDIO_SPUDone *)memalign(128, sizeof(PS3AUDIO_SPUDone));
    if (!spu_job || !spu_done) {
        goto failed;
    }
    SDL_memset(spu_job, 0, sizeof(PS3AUDIO_SPUJob));
    SDL_memset(spu_done, 0, sizeof(PS3AUDIO_SPUDone));

    if (sys_spu_image_import(&spu_image, PS3_SPUAudio, SYS_SPU_IMAGE_PROTECT) != CELL_OK) {
        goto failed;
    }
    sys_spu_thread_group_attribute_initialize(group_attr);
    sys_spu_thread_group_attribute_name(group_attr, "SDL PS3 audio");
    if (sys_spu_thread_group_create(&spu_group, 1, PS3AUDIO_SPU_PRIORITY, &group_attr) != CELL_OK) {
        sys_spu_image_close(&spu_image);
        goto failed;
    }
    sys_spu_thread_attribute_initialize(thread_attr);
    sys_spu_thread_attribute_name(thread_attr, "SDL PS3 audio mixer");
    args.arg1 = (Uint64)(uintptr_t)spu_job;
    args.arg2 = (Uint64)(uintptr_t)spu_done;
    args.arg3 = 0;
    args.arg4 = 0;
    if (sys_spu_thread_initialize(&spu_thread, spu_group, 0, &spu_image, &thread_attr, &args) != CELL_OK ||
        sys_spu_thread_group_start(spu_group) != CELL_OK) {
        sys_spu_thread_group_destroy(spu_group);
        sys_spu_image_close(&spu_image);
        goto failed;
    }
    return PS3AUDIO_SPU_RUNNING;

failed:
    /* The PPU does the work from now on */
    PS3AUDIO_StopSPU();
    return PS3AUDIO_SPU_FAILED;
}

/* Takes the SPU for this thread, starting it the first time */
static SDL_bool PS3AUDIO_LockSPU(void)
{
    if (!SDL_AtomicTryLock(&spu_lock)) {
        return SDL_FALSE; /* another thread has it */
    }
    if (!SDL_GetHintBoolean(SDL_HINT_PS3_AUDIO_SPU, SDL_TRUE)) {
        /* Turned off; give the SPU back */
        PS3AUDIO_StopSPU();
        spu_state = PS3AUDIO_SPU_NOT_STARTED;
        SDL_AtomicUnlock(&spu_lock);
        return SDL_FALSE;
    }
    if (spu_state == PS3AUDIO_SPU_NOT_STARTED) {
        spu_state = PS3AUDIO_StartSPU();
    }
    if (spu_state != PS3AUDIO_SPU_RUNNING) {
        SDL_AtomicUnlock(&spu_lock);
        return SDL_FALSE;
    }
    return SDL_TRUE;
}

/* Does the job in spu_job, waits for it and gives the SPU back */
static void PS3AUDIO_RunSPUJob(void)
{
    Uint32 number = ++spu_number;

    if (number == 0) { /* 0 makes the thread quit */
        number = spu_number = 1;
    }
    __sync(); /* the job and its data are in memory before the SPU reads them */
    sys_spu_thread_write_snr(spu_thread, 0, number);
    while (spu_done->done != number) {
    }
    __lwsync(); /* the results are read after the SPU wrote them */
    SDL_AtomicUnlock(&spu_lock);
}

SDL_bool SDL_PlatformMixAudioFormat(Uint8 *dst, const Uint8 *src, SDL_AudioFormat format, Uint32 len, int volume)
{
    /* SDL_MixAudioFormat() keeps the scaled sample in 16 bits, which only
       gives the same result without overflow up to the maximum volume */
    if (len < PS3AUDIO_SPU_MIN_MIX || volume <= 0 || volume > SDL_MIX_MAXVOLUME) {
        return SDL_FALSE;
    }
    if (format == AUDIO_S16MSB) {
        if (((uintptr_t)dst & 1) || ((uintptr_t)src & 1) || (len & 1)) {
            return SDL_FALSE;
        }
    } else if (format == AUDIO_F32MSB) {
        if (((uintptr_t)dst & 3) || ((uintptr_t)src & 3) || (len & 3)) {
            return SDL_FALSE;
        }
    } else {
        return SDL_FALSE;
    }
    if (!PS3AUDIO_LockSPU()) {
        return SDL_FALSE;
    }

    spu_job->job = PS3AUDIO_JOB_MIX;
    spu_job->is_float = (format == AUDIO_F32MSB);
    spu_job->src = (Uint64)(uintptr_t)src;
    spu_job->dst = (Uint64)(uintptr_t)dst;
    spu_job->len = len;
    spu_job->volume = volume;
    PS3AUDIO_RunSPUJob();
    return SDL_TRUE;
}

static Uint32 PS3AUDIO_Gcd(Uint32 a, Uint32 b)
{
    while (b) {
        const Uint32 t = a % b;
        a = b;
        b = t;
    }
    return a;
}

SDL_bool SDL_PlatformResampleAudio(int chans, int inrate, int outrate,
                                   const float *lpadding, const float *rpadding, int paddinglen,
                                   const float *inbuf, int inframes, float *outbuf, int outframes)
{
    /* The filter uses five frames each side, see the SPU program */
    if (outframes < PS3AUDIO_SPU_MIN_FRAMES || chans < 1 || chans > PS3AUDIO_SPU_MAX_CHANS ||
        inrate <= 0 || outrate <= 0 || paddinglen < 5 ||
        (Uint32)outrate / PS3AUDIO_Gcd((Uint32)inrate, (Uint32)outrate) > PS3AUDIO_SPU_MAX_PHASES ||
        ((uintptr_t)lpadding & 3) || ((uintptr_t)rpadding & 3) ||
        ((uintptr_t)inbuf & 3) || ((uintptr_t)outbuf & 3)) {
        return SDL_FALSE;
    }
    if (!PS3AUDIO_LockSPU()) {
        return SDL_FALSE;
    }

    spu_job->job = PS3AUDIO_JOB_RESAMPLE;
    spu_job->src = (Uint64)(uintptr_t)inbuf;
    spu_job->dst = (Uint64)(uintptr_t)outbuf;
    spu_job->lpadding = (Uint64)(uintptr_t)(lpadding + (paddinglen - 5) * chans);
    spu_job->rpadding = (Uint64)(uintptr_t)rpadding;
    spu_job->chans = (Uint32)chans;
    spu_job->inrate = (Uint32)inrate;
    spu_job->outrate = (Uint32)outrate;
    spu_job->inframes = (Uint32)inframes;
    spu_job->outframes = (Uint32)outframes;
    PS3AUDIO_RunSPUJob();
    return SDL_TRUE;
}

void PS3AUDIO_QuitSPU(void)
{
    SDL_AtomicLock(&spu_lock);
    PS3AUDIO_StopSPU();
    spu_state = PS3AUDIO_SPU_NOT_STARTED;
    SDL_AtomicUnlock(&spu_lock);
}

#endif /* SDL_AUDIO_DRIVER_PS3 && SDL_AUDIO_PLATFORM_ACCELERATION */

/* vi: set ts=4 sw=4 expandtab: */
