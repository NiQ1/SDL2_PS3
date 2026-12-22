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

/* Mixing, resampling and 16-bit to and from float conversion on an SPU
   (see spu/SDL_ps3_spuaudio.spu.c); conversion is done with VMX on the PPU
   when the SPU can't do it, or the buffer is too short to be worth it.

   A SPURS task in SDL's SPURS instance (see SDL_PS3AcquireSPURS()) does the
   jobs, started the first time it's needed, so the SPU is shared with any
   other workloads there, such as SDL_mixer's MP3 decoder. Each job is done
   while the calling thread waits, as the callers expect the work to be done
   when they return; the SPU does it several times faster. For long jobs
   the thread sleeps while it waits, woken by a SPURS event flag the task
   sets, so the PPU runs the game's other threads meanwhile; for short ones
   it spins, as going to sleep and waking up costs the PPU more than that
   (about 5 microseconds) and makes the job take longer (about 20), but
   only for 50 microseconds: then it sleeps between looks, if the SPU is
   kept from the job (PS3_PauseForSPU()). Only one thread uses the SPU at a
   time, and the others do their work on the PPU meanwhile
   instead of waiting. */

#include "SDL_audio.h"
#include "SDL_atomic.h"
#include "SDL_hints.h"
#include "SDL_system.h"
#include "SDL_timer.h"
#include "../SDL_audio_c.h"
#include "SDL_ps3audio.h"
#include "SDL_ps3audio_convert.h"
#include "../../core/ps3/SDL_ps3spurs.h"

#include <ppu_intrinsics.h>
#include <stdlib.h>

#include "SDL_spuaudio_ps3_compiled.h"

#define PS3AUDIO_SPU_PRIORITY   1    /* SPURS priority (1-15); ahead of other workloads */
#define PS3AUDIO_SPU_STACK      (16 * 1024) /* must match the SPU program */
#define PS3AUDIO_SPU_START_WAIT 1000 /* ms for the task to answer when started */
#define PS3AUDIO_SPU_MIN_MIX    1024 /* bytes; less is quicker on the PPU */
#define PS3AUDIO_SPU_MIN_FRAMES 128  /* resampled frames; less is quicker on the PPU */
#define PS3AUDIO_SPU_MIN_CONVERT 8192 /* converted samples; less costs the PPU less with VMX */
#define PS3AUDIO_SPU_SLEEP_MIX  8192 /* mixed samples from which the PPU sleeps while waiting */
#define PS3AUDIO_SPU_MAX_CHANS  8
#define PS3AUDIO_SPU_MAX_PHASES 1024 /* see the SPU program */
#define PS3AUDIO_SPU_MAX_STEP   64   /* input frames per output frame; see the SPU program */

#define PS3AUDIO_JOB_NOP      0
#define PS3AUDIO_JOB_MIX      1
#define PS3AUDIO_JOB_RESAMPLE 2
#define PS3AUDIO_JOB_QUIT     3
#define PS3AUDIO_JOB_CONVERT  4
#define PS3AUDIO_JOB_CONVERT_S16 5

/* Must match the SPU program */
typedef struct
{
    Uint32 job;
    Uint32 is_float;
    Uint64 src;
    Uint64 dst;
    Uint32 len; /* mixing: bytes; converting: samples */
    Sint32 volume;
    Uint64 lpadding;
    Uint64 rpadding;
    Uint32 chans;
    Uint32 inrate;
    Uint32 outrate;
    Uint32 inframes;
    Uint32 outframes;
    Uint32 number; /* reported back when done */
    Uint64 wake;   /* event flag to set when done, or 0 */
    Uint32 pad[12];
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
static PS3_SPURSTasks *spu_tasks;
static CellSpursEventFlag *spu_flag; /* NULL if the PPU looks every so often instead */
static Uint32 spu_number;

/* Sends the job in spu_job and waits up to timeout ms (forever if 0) for it,
   asleep if long_job says it takes long enough to be worth it. Otherwise,
   and with a timeout, as the event flag has none, the PPU looks every so
   often (PS3_PauseForSPU()). */
static SDL_bool PS3AUDIO_SendSPUJob(Uint32 timeout, SDL_bool long_job)
{
    const Uint64 sent = __mftb();
    const Uint64 start = timeout ? SDL_GetTicks64() : 0;
    const SDL_bool sleep = (spu_flag && long_job && !timeout) ? SDL_TRUE : SDL_FALSE;
    Uint32 number = ++spu_number;
    uint16_t bits;

    if (number == 0) {
        number = spu_number = 1;
    }
    spu_job->number = number;
    spu_job->wake = sleep ? (Uint64)(uintptr_t)spu_flag : 0;
    __sync(); /* the job and its data are in memory before the SPU reads them */
    if (!PS3_SignalSPURSTask(spu_tasks, 0)) {
        return SDL_FALSE;
    }
    /* A wake left over from a job that was seen to be done without waiting
       only means another look at done */
    while (spu_done->done != number) {
        if (sleep) {
            bits = 1;
            if (cellSpursEventFlagWait(spu_flag, &bits, CELL_SPURS_EVENT_FLAG_OR) != CELL_OK) {
                return SDL_FALSE; /* don't know when it'll be done */
            }
        } else {
            if (timeout && SDL_GetTicks64() - start > timeout) {
                return SDL_FALSE;
            }
            PS3_PauseForSPU(sent);
        }
    }
    __lwsync(); /* the results are read after the SPU wrote them */
    return SDL_TRUE;
}

/* The event flag the task wakes the waiting thread with; without it the
   thread looks every so often */
static void PS3AUDIO_CreateFlag(void)
{
    spu_flag = (CellSpursEventFlag *)memalign(CELL_SPURS_EVENT_FLAG_ALIGN, sizeof(CellSpursEventFlag));
    if (!spu_flag) {
        return;
    }
    if (cellSpursEventFlagInitializeIWL(spu_spurs, spu_flag, CELL_SPURS_EVENT_FLAG_CLEAR_AUTO,
                                        CELL_SPURS_EVENT_FLAG_SPU2PPU) != CELL_OK ||
        cellSpursEventFlagAttachLv2EventQueue(spu_flag) != CELL_OK) {
        free(spu_flag);
        spu_flag = NULL;
    }
}

static void PS3AUDIO_DestroyFlag(void)
{
    if (spu_flag) {
        cellSpursEventFlagDetachLv2EventQueue(spu_flag);
        free(spu_flag);
        spu_flag = NULL;
    }
}

static void PS3AUDIO_StopSPU(void)
{
    if (spu_tasks) {
        spu_job->job = PS3AUDIO_JOB_QUIT;
        __sync();
        if (!PS3_DestroySPURSTasks(spu_tasks, PS3AUDIO_SPU_START_WAIT)) {
            /* It never ran; leave everything it uses rather than wait forever */
            spu_spurs = NULL;
            spu_job = NULL;
            spu_done = NULL;
            spu_flag = NULL;
        }
        spu_tasks = NULL;
    }
    PS3AUDIO_DestroyFlag();
    if (spu_spurs) {
        SDL_PS3ReleaseSPURS();
        spu_spurs = NULL;
    }
    free(spu_job);
    free(spu_done);
    spu_job = NULL;
    spu_done = NULL;
}

static PS3AUDIO_SPUState PS3AUDIO_StartSPU(void)
{
    CellSpursTaskArgument args;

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
    PS3AUDIO_CreateFlag();
    SDL_zero(args);
    args.u64[0] = (Uint64)(uintptr_t)spu_job;
    args.u64[1] = (Uint64)(uintptr_t)spu_done;
    spu_tasks = PS3_CreateSPURSTasks(spu_spurs, "SDL audio", PS3AUDIO_SPU_PRIORITY, PS3_SPUAudio,
                                     PS3AUDIO_SPU_STACK, 1, &args);
    if (!spu_tasks) {
        goto failed;
    }

    /* Make sure it's working before giving it real jobs */
    spu_job->job = PS3AUDIO_JOB_NOP;
    if (!PS3AUDIO_SendSPUJob(PS3AUDIO_SPU_START_WAIT, SDL_FALSE)) {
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

/* Does the job in spu_job, waits for it (asleep if long_job) and gives the
   SPU back. Returns SDL_FALSE if it couldn't be sent. */
static SDL_bool PS3AUDIO_RunSPUJob(SDL_bool long_job)
{
    const SDL_bool sent = PS3AUDIO_SendSPUJob(0, long_job);

    SDL_AtomicUnlock(&spu_lock);
    return sent;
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
    if (!PS3_SPUCanAccess(dst, len) || !PS3_SPUCanAccess(src, len) || !PS3AUDIO_LockSPU()) {
        return SDL_FALSE;
    }

    spu_job->job = PS3AUDIO_JOB_MIX;
    spu_job->is_float = (format == AUDIO_F32MSB);
    spu_job->src = (Uint64)(uintptr_t)src;
    spu_job->dst = (Uint64)(uintptr_t)dst;
    spu_job->len = len;
    spu_job->volume = volume;
    return PS3AUDIO_RunSPUJob((len / (SDL_AUDIO_BITSIZE(format) / 8) >= PS3AUDIO_SPU_SLEEP_MIX) ? SDL_TRUE : SDL_FALSE);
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
        (Uint64)inrate > (Uint64)outrate * PS3AUDIO_SPU_MAX_STEP ||
        ((uintptr_t)lpadding & 3) || ((uintptr_t)rpadding & 3) ||
        ((uintptr_t)inbuf & 3) || ((uintptr_t)outbuf & 3) ||
        !PS3_SPUCanAccess(lpadding, (size_t)paddinglen * chans * sizeof(float)) ||
        !PS3_SPUCanAccess(rpadding, (size_t)paddinglen * chans * sizeof(float)) ||
        (inframes > 0 && !PS3_SPUCanAccess(inbuf, (size_t)inframes * chans * sizeof(float))) ||
        !PS3_SPUCanAccess(outbuf, (size_t)outframes * chans * sizeof(float))) {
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
    return PS3AUDIO_RunSPUJob(SDL_TRUE); /* even the shortest take long enough */
}

/* AUDIO_F32SYS to AUDIO_S16SYS in place, as SDL_Convert_F32_to_S16_Scalar() */
static void SDLCALL PS3AUDIO_Convert_F32_to_S16(SDL_AudioCVT *cvt, SDL_AudioFormat format)
{
    const int count = cvt->len_cvt / (int)sizeof(float);
    float *buf = (float *)cvt->buf;
    SDL_bool converted = SDL_FALSE;

    if (count >= PS3AUDIO_SPU_MIN_CONVERT && !((uintptr_t)buf & 3) &&
        PS3_SPUCanAccess(buf, (size_t)count * sizeof(float)) && PS3AUDIO_LockSPU()) {
        spu_job->job = PS3AUDIO_JOB_CONVERT;
        spu_job->src = (Uint64)(uintptr_t)buf;
        spu_job->dst = (Uint64)(uintptr_t)buf;
        spu_job->len = (Uint32)count;
        converted = PS3AUDIO_RunSPUJob(SDL_TRUE); /* as long as they're worth sending */
    }
    if (!converted) {
        PS3_ConvertF32ToS16((int16_t *)buf, buf, count);
    }

    cvt->len_cvt /= 2;
    if (cvt->filters[++cvt->filter_index]) {
        cvt->filters[cvt->filter_index](cvt, AUDIO_S16SYS);
    }
}

/* AUDIO_S16SYS to AUDIO_F32SYS in place, as SDL_Convert_S16_to_F32_Scalar().
   The SPU takes buffers that start on a 16 byte boundary. */
static void SDLCALL PS3AUDIO_Convert_S16_to_F32(SDL_AudioCVT *cvt, SDL_AudioFormat format)
{
    const int count = cvt->len_cvt / (int)sizeof(Sint16);
    SDL_bool converted = SDL_FALSE;

    if (count >= PS3AUDIO_SPU_MIN_CONVERT && !((uintptr_t)cvt->buf & 15) &&
        PS3_SPUCanAccess(cvt->buf, (size_t)count * sizeof(float)) && PS3AUDIO_LockSPU()) {
        spu_job->job = PS3AUDIO_JOB_CONVERT_S16;
        spu_job->src = (Uint64)(uintptr_t)cvt->buf;
        spu_job->dst = (Uint64)(uintptr_t)cvt->buf;
        spu_job->len = (Uint32)count;
        converted = PS3AUDIO_RunSPUJob(SDL_TRUE);
    }
    if (!converted) {
        PS3_ConvertS16ToF32((float *)cvt->buf, (const int16_t *)cvt->buf, count);
    }

    cvt->len_cvt *= 2;
    if (cvt->filters[++cvt->filter_index]) {
        cvt->filters[cvt->filter_index](cvt, AUDIO_F32SYS);
    }
}

void SDL_PlatformChooseAudioConverters(void)
{
    SDL_Convert_F32_to_S16 = PS3AUDIO_Convert_F32_to_S16;
    SDL_Convert_S16_to_F32 = PS3AUDIO_Convert_S16_to_F32;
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
