/*
  SDL_mixer:  An audio mixer library based on the SDL library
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

/* libmodplug's mixing on an SPU.

   modplug.sprx exports these in place of ModPlug_Load(), ModPlug_Unload()
   and ModPlug_Read() (see modplug_exports.c), so music_modplug.c uses them
   as it is. ModPlug_Read() plays the song as CSoundFile::Read() does, but
   has the channels mixed by an SPU (spu/ps3modplug.spu.cpp), a part of up
   to MIXBUFFERSIZE frames at a time, in SDL's SPURS instance
   (SDL_PS3AcquireSPURS(), which SDL gives modules, as SDL_LoadObject()
   loads them). The audio is the same as libmodplug's.

   There's one SPU task for the module, which all songs share, as they
   share libmodplug's mixing state; it's there while a song is loaded.
   Reverb and more than two channels are mixed on the PPU, as is
   everything when the hint SDL_MIXER_PS3_SPU_DECODING is "0". */

#include "SDL_ps3prx.h"

#include <stdlib.h>
#include <string.h>
#include <sys/timer.h>
#include <cell/spurs.h>
#include <ppu_intrinsics.h>

#include "libmodplug/stdafx.h"
#include "libmodplug/sndfile.h"
#include "modplug.h"

#include "ps3modplug_shared.h"
#include "ps3modplug_spu_compiled.h"

/* As modplug.cpp has it */
struct _ModPlugFile
{
    CSoundFile mSoundFile;
};

/* From libmodplug's fastmix.cpp and sndmix.cpp */
typedef DWORD (MPPASMCALL *LPCONVERTPROC)(LPVOID, int *, DWORD, LPLONG, LPLONG);
extern DWORD MPPASMCALL X86_Convert32To8(LPVOID lpBuffer, int *, DWORD nSamples, LPLONG, LPLONG);
extern DWORD MPPASMCALL X86_Convert32To16(LPVOID lpBuffer, int *, DWORD nSamples, LPLONG, LPLONG);
extern DWORD MPPASMCALL X86_Convert32To24(LPVOID lpBuffer, int *, DWORD nSamples, LPLONG, LPLONG);
extern DWORD MPPASMCALL X86_Convert32To32(LPVOID lpBuffer, int *, DWORD nSamples, LPLONG, LPLONG);
extern VOID MPPASMCALL X86_InterleaveFrontRear(int *pFrontBuf, int *pRearBuf, DWORD nSamples);
extern VOID MPPASMCALL X86_StereoFill(int *pBuffer, UINT nSamples, LPLONG lpROfs, LPLONG lpLOfs);
extern VOID MPPASMCALL X86_MonoFromStereo(int *pMixBuf, UINT nSamples);
extern int MixSoundBuffer[MIXBUFFERSIZE*4];
extern int MixRearBuffer[MIXBUFFERSIZE*2];
extern LONG gnDryROfsVol;
extern LONG gnDryLOfsVol;
#ifndef MODPLUG_NO_REVERB
extern UINT gnReverbSend;
#endif

/* The interpolation tables, which fastmix.cpp makes */
class CzCUBICSPLINE
{
public:
    static signed short lut[];
};
class CzWINDOWEDFIR
{
public:
    static signed short lut[];
};

PS3MODPLUG_ASSERT(mix_bytes, offsetof(MODCHANNEL, pSample) == PS3MODPLUG_MIX_BYTES);
PS3MODPLUG_ASSERT(channels, MAX_CHANNELS == PS3MODPLUG_MAX_CHANNELS);
PS3MODPLUG_ASSERT(frames, MIXBUFFERSIZE == PS3MODPLUG_MAX_FRAMES);

#define MOD_HINT_SPU_DECODING "SDL_MIXER_PS3_SPU_DECODING"
#define MOD_PRIORITY   2       /* SPURS priority, after SDL's own audio work */
#define MOD_TIMEOUT_US 2000000
#define MOD_POLL_US    50
#define MOD_LS_SIZE    0x40000

/* The SDL functions this uses, from the program */
typedef struct CellSpurs *(*AcquireSPURSFunc)(void);
typedef void (*ReleaseSPURSFunc)(void);
typedef int (*GetHintBooleanFunc)(const char *name, int default_value);

/* Everything here is used with the lock held */
static volatile int lock;
static int songs;                   /* loaded */
static bool broken;                 /* the SPU failed: mix on the PPU from now on */
static struct CellSpurs *spurs;
static CellSpursTaskset2 *taskset;
static CellSpursTaskId task;
static bool task_started;
static void *context;
static PS3ModPlug_Control *control;
static PS3ModPlug_Done *done;
static PS3ModPlug_Channel *records;
static int *mix;
static signed short *tables;        /* the spline table, then the FIR table */
static uint32_t submitted;

static void Lock(void)
{
    while (__sync_lock_test_and_set(&lock, 1)) {
        sys_timer_usleep(MOD_POLL_US);
    }
}

static void Unlock(void)
{
    __sync_lock_release(&lock);
}

/********************************* The task *********************************/

/* Which parts of the local store a task's context save keeps: its
   writable data (the tables and buffers) and its stack */
static bool GetSaveLsPattern(const uint8_t *elf, CellSpursTaskLsPattern *pattern)
{
    CellSpursTaskLsPattern part;
    uint32_t phoff;
    uint16_t phentsize, phnum, i;

    memcpy(&phoff, elf + 28, 4);
    memcpy(&phentsize, elf + 42, 2);
    memcpy(&phnum, elf + 44, 2);
    if (cellSpursTaskGenerateLsPattern(pattern, MOD_LS_SIZE - PS3MODPLUG_STACK, PS3MODPLUG_STACK) != CELL_OK) {
        return false;
    }
    for (i = 0; i < phnum; ++i) {
        const uint8_t *ph = elf + phoff + (uint32_t)i * phentsize;
        uint32_t type, vaddr, memsz, flags, start, end;

        memcpy(&type, ph + 0, 4);
        memcpy(&vaddr, ph + 8, 4);
        memcpy(&memsz, ph + 20, 4);
        memcpy(&flags, ph + 24, 4);
        if (type != 1 /* PT_LOAD */ || !(flags & 2 /* PF_W */) || memsz == 0) {
            continue;
        }
        start = vaddr & ~2047U;
        end = (vaddr + memsz + 2047) & ~2047U;
        if (cellSpursTaskGenerateLsPattern(&part, start, end - start) != CELL_OK) {
            return false;
        }
        pattern->u64[0] |= part.u64[0];
        pattern->u64[1] |= part.u64[1];
    }
    return true;
}

static bool Signal(void)
{
    __sync();
    return cellSpursSendSignal((CellSpursTaskset *)taskset, task) == CELL_OK;
}

/* Waits for the task to have done the jobs asked for */
static bool WaitDone(void)
{
    int waited = 0;

    while ((int32_t)(((volatile PS3ModPlug_Done *)done)->done - submitted) < 0) {
        if (waited >= MOD_TIMEOUT_US) {
            return false;
        }
        sys_timer_usleep(MOD_POLL_US);
        waited += MOD_POLL_US;
    }
    __lwsync(); /* what the SPU wrote is read after it */
    return true;
}

/* Frees what the task used; if it may still be running, it's left */
static void FreeTask(void)
{
    if (!broken) {
        free(context);
        free(control);
        free(done);
        free(records);
        free(mix);
        free(tables);
    }
    context = NULL;
    control = NULL;
    done = NULL;
    records = NULL;
    mix = NULL;
    tables = NULL;
}

static void StopTask(void)
{
    if (task_started) {
        int exit_code, waited = 0;

        control->quit = 1;
        Signal();
        while (cellSpursTryJoinTask2(taskset, task, &exit_code) != CELL_OK) {
            if (waited >= MOD_TIMEOUT_US) {
                broken = true; /* it never ran: leave it all */
                break;
            }
            sys_timer_usleep(MOD_POLL_US);
            waited += MOD_POLL_US;
        }
        task_started = false;
    }
    if (taskset && !broken) {
        cellSpursShutdownTaskset((CellSpursTaskset *)taskset);
        cellSpursJoinTaskset((CellSpursTaskset *)taskset);
        free(taskset);
    }
    taskset = NULL;
    FreeTask();
    if (spurs) {
        ReleaseSPURSFunc release = (ReleaseSPURSFunc)SDL_PS3PRX_GetProgramFunction("SDL_PS3ReleaseSPURS");
        if (release) {
            release();
        }
        spurs = NULL;
    }
}

static bool StartTask(void)
{
    AcquireSPURSFunc acquire = (AcquireSPURSFunc)SDL_PS3PRX_GetProgramFunction("SDL_PS3AcquireSPURS");
    CellSpursTasksetAttribute2 set_attr;
    CellSpursTaskAttribute2 attr;
    CellSpursTaskArgument args;
    uint32_t context_size;
    int waited = 0;

    if (!acquire || !(spurs = acquire())) {
        return false;
    }
    taskset = (CellSpursTaskset2 *)memalign(CELL_SPURS_TASKSET2_ALIGN, sizeof(CellSpursTaskset2));
    if (!taskset) {
        return false;
    }
    cellSpursTasksetAttribute2Initialize(&set_attr);
    set_attr.name = "SDL_mixer MOD";
    memset(set_attr.priority, MOD_PRIORITY, sizeof(set_attr.priority));
    set_attr.maxContention = 1;
    if (cellSpursCreateTaskset2(spurs, taskset, &set_attr) != CELL_OK) {
        free(taskset);
        taskset = NULL;
        return false;
    }

    cellSpursTaskAttribute2Initialize(&attr);
    if (!GetSaveLsPattern(PS3ModPlug_SPUProgram, &attr.lsPattern) ||
        cellSpursTaskGetContextSaveAreaSize(&context_size, &attr.lsPattern) != CELL_OK) {
        return false;
    }
    context = memalign(CELL_SPURS_TASK_CONTEXT_ALIGN, context_size);
    control = (PS3ModPlug_Control *)memalign(128, sizeof(*control));
    done = (PS3ModPlug_Done *)memalign(128, sizeof(*done));
    records = (PS3ModPlug_Channel *)memalign(128, PS3MODPLUG_MAX_CHANNELS * sizeof(*records));
    mix = (int *)memalign(128, PS3MODPLUG_MAX_FRAMES * 2 * sizeof(int));
    tables = (signed short *)memalign(128, PS3MODPLUG_SPLINE_BYTES + PS3MODPLUG_FIR_BYTES);
    if (!context || !control || !done || !records || !mix || !tables) {
        return false;
    }
    memset(control, 0, sizeof(*control));
    memset(done, 0, sizeof(*done));
    memcpy(tables, CzCUBICSPLINE::lut, PS3MODPLUG_SPLINE_BYTES);
    memcpy((uint8_t *)tables + PS3MODPLUG_SPLINE_BYTES, CzWINDOWEDFIR::lut, PS3MODPLUG_FIR_BYTES);
    control->channels = (uint32_t)(uintptr_t)records;
    control->mix = (uint32_t)(uintptr_t)mix;
    control->spline = (uint32_t)(uintptr_t)tables;
    control->fir = (uint32_t)(uintptr_t)tables + PS3MODPLUG_SPLINE_BYTES;
    submitted = 0;

    attr.sizeContext = context_size;
    attr.eaContext = (uint64_t)(uintptr_t)context;
    attr.name = "SDL_mixer MOD";
    memset(&args, 0, sizeof(args));
    args.u64[0] = (uint64_t)(uintptr_t)control;
    args.u64[1] = (uint64_t)(uintptr_t)done;
    if (cellSpursCreateTask2(taskset, &task, PS3ModPlug_SPUProgram, &args, &attr) != CELL_OK) {
        return false;
    }
    task_started = true;

    /* It reads the tables */
    if (!Signal()) {
        broken = true;
        return false;
    }
    while (((volatile PS3ModPlug_Done *)done)->status != PS3MODPLUG_STATUS_READY) {
        if (waited >= MOD_TIMEOUT_US) {
            broken = true;
            return false;
        }
        sys_timer_usleep(MOD_POLL_US);
        waited += MOD_POLL_US;
    }
    __lwsync();
    return true;
}

/* Whether to mix on the SPU, starting the task if it isn't there */
static bool UseSPU(void)
{
    GetHintBooleanFunc get_hint = (GetHintBooleanFunc)SDL_PS3PRX_GetProgramFunction("SDL_GetHintBoolean");

    if (broken || (get_hint && !get_hint(MOD_HINT_SPU_DECODING, 1))) {
        return false;
    }
    if (!task_started && !StartTask()) {
        StopTask();
        broken = true;
        return false;
    }
    return true;
}

/********************************** Mixing **********************************/

/* Where the memory of a channel's sample is, which libmodplug allocates
   with room around it (CSoundFile::AllocateSample()) */
static void GetReadable(const MODCHANNEL *chn, uint32_t *start, uint32_t *end)
{
    const MODINSTRUMENT *ins = chn->pInstrument;
    const uint8_t *sample = (const uint8_t *)chn->pCurrentSample;

    if (!sample) {
        *start = *end = 0;
    } else if (ins && (const uint8_t *)ins->pSample == sample) {
        const uint32_t frame_bytes = ((ins->uFlags & CHN_16BIT) ? 2 : 1) * ((ins->uFlags & CHN_STEREO) ? 2 : 1);
        *start = (uint32_t)(uintptr_t)(sample - 16);
        *end = (uint32_t)(uintptr_t)sample + (ins->nLength + 6) * frame_bytes + 16;
    } else {
        const uint32_t frame_bytes = ((chn->dwFlags & CHN_16BIT) ? 2 : 1) * ((chn->dwFlags & CHN_STEREO) ? 2 : 1);
        *start = (uint32_t)(uintptr_t)sample;
        *end = (uint32_t)(uintptr_t)sample + chn->nLength * frame_bytes;
    }
}

/* X86_StereoFill() and CSoundFile::CreateStereoMix() on the SPU; false if
   it couldn't, with nothing changed */
static bool MixOnSPU(CSoundFile *sf, int count, UINT *used)
{
    const UINT channels = sf->m_nMixChannels;
    UINT i;

    for (i = 0; i < channels; ++i) {
        const MODCHANNEL *chn = &sf->Chn[sf->ChnMix[i]];
        PS3ModPlug_Channel *record = &records[i];

        memcpy(record->mix, chn, PS3MODPLUG_MIX_BYTES);
        record->new_right_vol = chn->nNewRightVol;
        record->new_left_vol = chn->nNewLeftVol;
        record->fade_out_vol = chn->nFadeOutVol;
        GetReadable(chn, &record->readable_start, &record->readable_end);
    }
    control->count = channels;
    control->frames = (uint32_t)count;
    control->sound_setup = CSoundFile::gdwSoundSetup;
    control->max_mix_channels = CSoundFile::m_nMaxMixChannels;
    control->dry_rofs = gnDryROfsVol;
    control->dry_lofs = gnDryLOfsVol;
    control->submitted = ++submitted;
    if (!Signal() || !WaitDone()) {
        broken = true; /* it may still write to what it has */
        return false;
    }

    for (i = 0; i < channels; ++i) {
        memcpy(&sf->Chn[sf->ChnMix[i]], records[i].mix, PS3MODPLUG_MIX_BYTES);
    }
    memcpy(MixSoundBuffer, mix, (size_t)count * 2 * sizeof(int));
    gnDryROfsVol = done->dry_rofs;
    gnDryLOfsVol = done->dry_lofs;
    *used = done->used;
    return true;
}

/* CSoundFile::Read() (from sndmix.cpp, with NO_AGC), with the mixing on
   the SPU */
static UINT Read(CSoundFile *sf, LPVOID lpDestBuffer, UINT cbBuffer)
{
    LPBYTE lpBuffer = (LPBYTE)lpDestBuffer;
    LPCONVERTPROC pCvt = X86_Convert32To8;
    UINT lRead, lMax, lSampleSize, lCount, lSampleCount, nStat=0;
    LONG nVUMeterMin = 0x7FFFFFFF, nVUMeterMax = -0x7FFFFFFF;
    UINT nMaxPlugins;

    {
        nMaxPlugins = MAX_MIXPLUGINS;
        while ((nMaxPlugins > 0) && (!sf->m_MixPlugins[nMaxPlugins-1].pMixPlugin)) nMaxPlugins--;
    }
    sf->m_nMixStat = 0;
    lSampleSize = CSoundFile::gnChannels;
    if (CSoundFile::gnBitsPerSample == 16) { lSampleSize *= 2; pCvt = X86_Convert32To16; }
#ifndef MODPLUG_FASTSOUNDLIB
    else if (CSoundFile::gnBitsPerSample == 24) { lSampleSize *= 3; pCvt = X86_Convert32To24; }
    else if (CSoundFile::gnBitsPerSample == 32) { lSampleSize *= 4; pCvt = X86_Convert32To32; }
#endif
    lMax = cbBuffer / lSampleSize;
    if ((!lMax) || (!lpBuffer) || (!sf->m_nChannels)) return 0;
    lRead = lMax;
    if (sf->m_dwSongFlags & SONG_ENDREACHED) goto MixDone;
    while (lRead > 0)
    {
        // Update Channel Data
        if (!sf->m_nBufferCount)
        {
#ifndef MODPLUG_FASTSOUNDLIB
            if (sf->m_dwSongFlags & SONG_FADINGSONG)
            {
                sf->m_dwSongFlags |= SONG_ENDREACHED;
                sf->m_nBufferCount = lRead;
            } else
#endif
            if (!sf->ReadNote())
            {
#ifndef MODPLUG_FASTSOUNDLIB
                if (!sf->FadeSong(FADESONGDELAY))
#endif
                {
                    sf->m_dwSongFlags |= SONG_ENDREACHED;
                    if (lRead == lMax) goto MixDone;
                    sf->m_nBufferCount = lRead;
                }
            }
        }
        lCount = sf->m_nBufferCount;
        if (lCount > MIXBUFFERSIZE) lCount = MIXBUFFERSIZE;
        if (lCount > lRead) lCount = lRead;
        if (!lCount) break;
        lSampleCount = lCount;
#ifndef MODPLUG_NO_REVERB
        gnReverbSend = 0;
#endif
        // Resetting sound buffer, and mixing
        UINT used;
        if (broken || CSoundFile::gnChannels > 2 ||
#ifndef MODPLUG_NO_REVERB
            (CSoundFile::gdwSoundSetup & SNDMIX_REVERB) ||
#endif
            !MixOnSPU(sf, (int)lCount, &used))
        {
            X86_StereoFill(MixSoundBuffer, lSampleCount, &gnDryROfsVol, &gnDryLOfsVol);
            used = sf->CreateStereoMix(lCount);
        }
        if (CSoundFile::gnChannels >= 2)
        {
            lSampleCount *= 2;
            sf->m_nMixStat += used;
            CSoundFile::ProcessStereoDSP(lCount);
        } else
        {
            sf->m_nMixStat += used;
            if (nMaxPlugins) ProcessPlugins(lCount);
            CSoundFile::ProcessStereoDSP(lCount);
            X86_MonoFromStereo(MixSoundBuffer, lCount);
        }
        nStat++;
        UINT lTotalSampleCount = lSampleCount;
#ifndef MODPLUG_FASTSOUNDLIB
        // Multichannel
        if (CSoundFile::gnChannels > 2)
        {
            X86_InterleaveFrontRear(MixSoundBuffer, MixRearBuffer, lSampleCount);
            lTotalSampleCount *= 2;
        }
        // Hook Function
        if (CSoundFile::gpSndMixHook)
        {
            CSoundFile::gpSndMixHook(MixSoundBuffer, lTotalSampleCount, CSoundFile::gnChannels);
        }
#endif
        // Perform clipping + VU-Meter
        lpBuffer += pCvt(lpBuffer, MixSoundBuffer, lTotalSampleCount, &nVUMeterMin, &nVUMeterMax);
        // Buffer ready
        lRead -= lCount;
        sf->m_nBufferCount -= lCount;
    }
MixDone:
    if (lRead) memset(lpBuffer, (CSoundFile::gnBitsPerSample == 8) ? 0x80 : 0, lRead * lSampleSize);
    // VU-Meter
    nVUMeterMin >>= (24-MIXING_ATTENUATION);
    nVUMeterMax >>= (24-MIXING_ATTENUATION);
    if (nVUMeterMax < nVUMeterMin) nVUMeterMax = nVUMeterMin;
    if ((CSoundFile::gnVUMeter = (UINT)(nVUMeterMax - nVUMeterMin)) > 0xFF) CSoundFile::gnVUMeter = 0xFF;
    if (nStat) { sf->m_nMixStat += nStat-1; sf->m_nMixStat /= nStat; }
    return lMax - lRead;
}

/******************************** The exports ********************************/

extern "C" ModPlugFile *PS3ModPlug_Load(const void *data, int size)
{
    ModPlugFile *file = ModPlug_Load(data, size);

    if (file) {
        Lock();
        ++songs;
        Unlock();
    }
    return file;
}

extern "C" void PS3ModPlug_Unload(ModPlugFile *file)
{
    Lock();
    ModPlug_Unload(file);
    if (--songs == 0) {
        StopTask();
    }
    Unlock();
}

extern "C" int PS3ModPlug_Read(ModPlugFile *file, void *buffer, int size)
{
    int result;

    Lock();
    if (UseSPU()) {
        result = (int)Read(&file->mSoundFile, buffer, (UINT)size) *
                 (int)(CSoundFile::gnBitsPerSample / 8 * CSoundFile::gnChannels);
    } else {
        result = ModPlug_Read(file, buffer, size);
    }
    Unlock();
    return result;
}
