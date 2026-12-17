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

   A SPURS task in SDL's SPURS instance (see SDL_PS3AcquireSPURS()) does the
   jobs, started the first time it's needed, so the SPU is shared with any
   other workloads there, such as SDL_mixer's MP3 decoder. Each job is done
   while the calling thread waits, as the callers expect the work to be done
   when they return; the SPU does it several times faster. Only one thread
   uses the SPU at a time, and the others do their work on the PPU meanwhile
   instead of waiting. */

#include "SDL_audio.h"
#include "SDL_atomic.h"
#include "SDL_hints.h"
#include "SDL_system.h"
#include "SDL_timer.h"
#include "../SDL_audio_c.h"
#include "SDL_ps3audio.h"

#include <ppu_intrinsics.h>
#include <stdlib.h>
#include <cell/spurs.h>

#include "SDL_spuaudio_ps3_compiled.h"

#define PS3AUDIO_SPU_PRIORITY   1    /* SPURS priority (1-15); ahead of other workloads */
#define PS3AUDIO_SPU_STACK      (16 * 1024) /* must match the SPU program */
#define PS3AUDIO_SPU_START_WAIT 1000 /* ms for the task to answer when started */
#define PS3AUDIO_SPU_MIN_MIX    1024 /* bytes; less is quicker on the PPU */
#define PS3AUDIO_SPU_MIN_FRAMES 128  /* resampled frames; less is quicker on the PPU */
#define PS3AUDIO_SPU_MAX_CHANS  8
#define PS3AUDIO_SPU_MAX_PHASES 1024 /* see the SPU program */

#define PS3AUDIO_JOB_NOP      0
#define PS3AUDIO_JOB_MIX      1
#define PS3AUDIO_JOB_RESAMPLE 2
#define PS3AUDIO_JOB_QUIT     3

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
    Uint32 number; /* reported back when done */
    Uint32 pad[14];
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
static struct CellSpurs *spu_spurs;
static CellSpursTaskset2 *spu_taskset;
static CellSpursTaskId spu_task;
static SDL_bool spu_task_created;
static void *spu_context;
static Uint32 spu_number;

/* Sends the job in spu_job and waits up to timeout ms (forever if 0) for it */
static SDL_bool PS3AUDIO_SendSPUJob(Uint32 timeout)
{
    const Uint64 start = timeout ? SDL_GetTicks64() : 0;
    Uint32 number = ++spu_number;

    if (number == 0) {
        number = spu_number = 1;
    }
    spu_job->number = number;
    __sync(); /* the job and its data are in memory before the SPU reads them */
    if (cellSpursSendSignal((CellSpursTaskset *)spu_taskset, spu_task) != CELL_OK) {
        return SDL_FALSE;
    }
    while (spu_done->done != number) {
        if (timeout && SDL_GetTicks64() - start > timeout) {
            return SDL_FALSE;
        }
    }
    __lwsync(); /* the results are read after the SPU wrote them */
    return SDL_TRUE;
}

static void PS3AUDIO_StopSPU(void)
{
    if (spu_task_created) {
        const Uint64 start = SDL_GetTicks64();
        int exit_code;

        spu_job->job = PS3AUDIO_JOB_QUIT;
        __sync();
        cellSpursSendSignal((CellSpursTaskset *)spu_taskset, spu_task);
        while (cellSpursTryJoinTask2(spu_taskset, spu_task, &exit_code) != CELL_OK) {
            if (SDL_GetTicks64() - start > PS3AUDIO_SPU_START_WAIT) {
                /* It never ran; leave it rather than wait forever */
                spu_taskset = NULL;
                spu_spurs = NULL;
                spu_context = NULL;
                spu_job = NULL;
                spu_done = NULL;
                break;
            }
            SDL_Delay(1);
        }
        spu_task_created = SDL_FALSE;
    }
    if (spu_taskset) {
        cellSpursDestroyTaskset2(spu_taskset);
        free(spu_taskset);
        spu_taskset = NULL;
    }
    if (spu_spurs) {
        SDL_PS3ReleaseSPURS();
        spu_spurs = NULL;
    }
    free(spu_context);
    free(spu_job);
    free(spu_done);
    spu_context = NULL;
    spu_job = NULL;
    spu_done = NULL;
}

/* The LS blocks to keep when the task is switched out: its writable segment
   (the code can be loaded again from the ELF) and its stack. The volatile
   area between them holds nothing worth keeping between jobs. */
static SDL_bool PS3AUDIO_GetSPUSavePattern(CellSpursTaskLsPattern *pattern)
{
    const Uint8 *elf = PS3_SPUAudio;
    const Uint32 phoff = SDL_SwapBE32(*(const Uint32 *)(elf + 28));
    const Uint16 phentsize = SDL_SwapBE16(*(const Uint16 *)(elf + 42));
    const Uint16 phnum = SDL_SwapBE16(*(const Uint16 *)(elf + 44));
    CellSpursTaskLsPattern part;
    Uint16 i;

    if (cellSpursTaskGenerateLsPattern(pattern, 0x40000 - PS3AUDIO_SPU_STACK, PS3AUDIO_SPU_STACK) != CELL_OK) {
        return SDL_FALSE;
    }
    for (i = 0; i < phnum; ++i) {
        const Uint8 *ph = elf + phoff + (Uint32)i * phentsize;
        const Uint32 type = SDL_SwapBE32(*(const Uint32 *)(ph + 0));
        const Uint32 vaddr = SDL_SwapBE32(*(const Uint32 *)(ph + 8));
        const Uint32 memsz = SDL_SwapBE32(*(const Uint32 *)(ph + 20));
        const Uint32 flags = SDL_SwapBE32(*(const Uint32 *)(ph + 24));
        Uint32 start, end;

        if (type != 1 /* PT_LOAD */ || !(flags & 2 /* PF_W */) || memsz == 0) {
            continue;
        }
        start = vaddr & ~2047U;
        end = (vaddr + memsz + 2047) & ~2047U;
        if (cellSpursTaskGenerateLsPattern(&part, start, end - start) != CELL_OK) {
            return SDL_FALSE;
        }
        pattern->u64[0] |= part.u64[0];
        pattern->u64[1] |= part.u64[1];
    }
    return SDL_TRUE;
}

static PS3AUDIO_SPUState PS3AUDIO_StartSPU(void)
{
    CellSpursTasksetAttribute2 taskset_attr;
    CellSpursTaskAttribute2 task_attr;
    CellSpursTaskArgument args;
    Uint32 context_size;

    spu_job = (PS3AUDIO_SPUJob *)memalign(128, sizeof(PS3AUDIO_SPUJob));
    spu_done = (PS3AUDIO_SPUDone *)memalign(128, sizeof(PS3AUDIO_SPUDone));
    if (!spu_job || !spu_done) {
        goto failed;
    }
    SDL_memset(spu_job, 0, sizeof(PS3AUDIO_SPUJob));
    SDL_memset(spu_done, 0, sizeof(PS3AUDIO_SPUDone));

    spu_spurs = SDL_PS3AcquireSPURS();
    if (!spu_spurs) {
        goto failed;
    }
    spu_taskset = (CellSpursTaskset2 *)memalign(CELL_SPURS_TASKSET2_ALIGN, sizeof(CellSpursTaskset2));
    if (!spu_taskset) {
        goto failed;
    }
    cellSpursTasksetAttribute2Initialize(&taskset_attr);
    taskset_attr.name = "SDL audio";
    SDL_memset(taskset_attr.priority, PS3AUDIO_SPU_PRIORITY, sizeof(taskset_attr.priority));
    taskset_attr.maxContention = 1;
    if (cellSpursCreateTaskset2(spu_spurs, spu_taskset, &taskset_attr) != CELL_OK) {
        free(spu_taskset);
        spu_taskset = NULL;
        goto failed;
    }

    cellSpursTaskAttribute2Initialize(&task_attr);
    if (!PS3AUDIO_GetSPUSavePattern(&task_attr.lsPattern) ||
        cellSpursTaskGetContextSaveAreaSize(&context_size, &task_attr.lsPattern) != CELL_OK) {
        goto failed;
    }
    spu_context = memalign(CELL_SPURS_TASK_CONTEXT_ALIGN, context_size);
    if (!spu_context) {
        goto failed;
    }
    task_attr.sizeContext = context_size;
    task_attr.eaContext = (Uint64)(uintptr_t)spu_context;
    task_attr.name = "SDL audio mixer";
    SDL_zero(args);
    args.u64[0] = (Uint64)(uintptr_t)spu_job;
    args.u64[1] = (Uint64)(uintptr_t)spu_done;
    if (cellSpursCreateTask2(spu_taskset, &spu_task, PS3_SPUAudio, &args, &task_attr) != CELL_OK) {
        goto failed;
    }
    spu_task_created = SDL_TRUE;

    /* Make sure it's working before giving it real jobs */
    spu_job->job = PS3AUDIO_JOB_NOP;
    if (!PS3AUDIO_SendSPUJob(PS3AUDIO_SPU_START_WAIT)) {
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

/* Does the job in spu_job, waits for it and gives the SPU back. Returns
   SDL_FALSE if it couldn't be sent. */
static SDL_bool PS3AUDIO_RunSPUJob(void)
{
    const SDL_bool sent = PS3AUDIO_SendSPUJob(0);

    SDL_AtomicUnlock(&spu_lock);
    return sent;
}

/* SPUs can't reach PPU thread stacks, which lv2 keeps in a segment of
   their own, so buffers there are left to the PPU */
#define PS3AUDIO_STACK_SEGMENT 0xD

static SDL_bool PS3AUDIO_CanDMA(const void *p, size_t len)
{
    const Uint64 start = (Uint64)(uintptr_t)p;

    return (start >> 28) != PS3AUDIO_STACK_SEGMENT && ((start + len - 1) >> 28) != PS3AUDIO_STACK_SEGMENT;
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
    if (!PS3AUDIO_CanDMA(dst, len) || !PS3AUDIO_CanDMA(src, len) || !PS3AUDIO_LockSPU()) {
        return SDL_FALSE;
    }

    spu_job->job = PS3AUDIO_JOB_MIX;
    spu_job->is_float = (format == AUDIO_F32MSB);
    spu_job->src = (Uint64)(uintptr_t)src;
    spu_job->dst = (Uint64)(uintptr_t)dst;
    spu_job->len = len;
    spu_job->volume = volume;
    return PS3AUDIO_RunSPUJob();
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
        ((uintptr_t)inbuf & 3) || ((uintptr_t)outbuf & 3) ||
        !PS3AUDIO_CanDMA(lpadding, (size_t)paddinglen * chans * sizeof(float)) ||
        !PS3AUDIO_CanDMA(rpadding, (size_t)paddinglen * chans * sizeof(float)) ||
        (inframes > 0 && !PS3AUDIO_CanDMA(inbuf, (size_t)inframes * chans * sizeof(float))) ||
        !PS3AUDIO_CanDMA(outbuf, (size_t)outframes * chans * sizeof(float))) {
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
    return PS3AUDIO_RunSPUJob();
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
