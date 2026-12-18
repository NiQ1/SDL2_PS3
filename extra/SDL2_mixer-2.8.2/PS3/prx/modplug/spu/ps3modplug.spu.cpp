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

/* libmodplug's mixer on an SPU, as a SPURS task of modplug.sprx
   (ps3modplug.cpp).

   libmodplug plays the song on the PPU as usual (patterns, effects and
   envelopes, a tick at a time), and this mixes the channels' samples into
   the mix buffer, which is where nearly all of its time goes. It's
   CSoundFile::CreateStereoMix() (from libmodplug's fastmix.cpp, which is
   compiled in here as it is) with the samples read by DMA: each call of a
   mixing function gets a window of the sample in the local store, with
   the channel's sample pointer moved so that the function reads the
   window where it would have read the sample. Calls whose samples don't
   fit in the window are split, which doesn't change what they mix, as the
   functions keep everything in the channel between calls.

   The interpolation tables are copied from the PPU, whose libmodplug made
   them with its floating point (the SPU's rounds differently). */

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h> /* CELL_SPU_LS_PARAM */
#include <string.h>
#include <spu_intrinsics.h>
#include <spu_mfcio.h>
#include <cell/spurs/task.h>

#include "fastmix.cpp"

#include "../ps3modplug_shared.h"

/* No heap, a stack of PS3MODPLUG_STACK bytes; the rest of the LS is the
   volatile area */
CELL_SPU_LS_PARAM(0, 16 * 1024);

PS3MODPLUG_ASSERT(mix_bytes, offsetof(MODCHANNEL, pSample) == PS3MODPLUG_MIX_BYTES);
PS3MODPLUG_ASSERT(spline, sizeof(CzCUBICSPLINE::lut) == PS3MODPLUG_SPLINE_BYTES);
PS3MODPLUG_ASSERT(fir, sizeof(CzWINDOWEDFIR::lut) == PS3MODPLUG_FIR_BYTES);

/* What fastmix.cpp uses from the rest of libmodplug */
DWORD CSoundFile::gdwSoundSetup;
DWORD CSoundFile::gdwMixingFreq;
DWORD CSoundFile::gnBitsPerSample;
DWORD CSoundFile::gnChannels;
UINT CSoundFile::gnAGC;
UINT CSoundFile::m_nMaxMixChannels;
LONG gnDryROfsVol;
LONG gnDryLOfsVol;
LONG gnRvbROfsVol;
LONG gnRvbLOfsVol;
UINT gnReverbSend;

#define DMA_MAX      16384
#define WINDOW_BYTES 16384 /* of a sample in the local store */
#define TAPS_BEFORE  4     /* frames the interpolation reads around a position */
#define TAPS_AFTER   5

static PS3ModPlug_Control control __attribute__((aligned(128)));
static PS3ModPlug_Done done __attribute__((aligned(128)));
static PS3ModPlug_Channel records[PS3MODPLUG_MAX_CHANNELS] __attribute__((aligned(128)));
static MODCHANNEL channel;
static int mix_buffer[PS3MODPLUG_MAX_FRAMES * 2] __attribute__((aligned(128)));
static uint8_t window[WINDOW_BYTES + 32] __attribute__((aligned(128)));

/********************************** DMA ***********************************/

static void Wait(void)
{
    mfc_write_tag_mask(1);
    mfc_read_tag_status_all();
}

static void Get(void *ls, uint64_t ea, uint32_t size)
{
    uint8_t *p = (uint8_t *)ls;

    while (size) {
        const uint32_t n = size < DMA_MAX ? size : DMA_MAX;
        mfc_get(p, ea, n, 0, 0, 0);
        p += n;
        ea += n;
        size -= n;
    }
    Wait();
}

static void Put(const void *ls, uint64_t ea, uint32_t size)
{
    const uint8_t *p = (const uint8_t *)ls;

    while (size) {
        const uint32_t n = size < DMA_MAX ? size : DMA_MAX;
        mfc_put((void *)p, ea, n, 0, 0, 0);
        p += n;
        ea += n;
        size -= n;
    }
    Wait();
}

/* Reads [start, end) of main memory into the window, by the 16 byte blocks
   it's in, with zeros for what isn't in [readable_start, readable_end);
   returns where start is in the window */
static uint8_t *Load(int64_t start, int64_t end, int64_t readable_start, int64_t readable_end)
{
    const int64_t first = start & ~(int64_t)15;
    const int64_t last = (end + 15) & ~(int64_t)15;
    int64_t from = first < readable_start ? readable_start : first;
    int64_t to = last > readable_end ? readable_end : last;

    if (from < to) {
        /* The readable part, by its 16 byte blocks, which are in the same
           memory as it */
        const int64_t block_from = from & ~(int64_t)15;
        const int64_t block_to = (to + 15) & ~(int64_t)15;

        Get(window + (block_from - first), (uint64_t)block_from, (uint32_t)(block_to - block_from));
    } else {
        from = to = first;
    }
    if (from > first) {
        memset(window, 0, (size_t)(from - first));
    }
    if (to < last) {
        memset(window + (to - first), 0, (size_t)(last - to));
    }
    return window + (start - first);
}

/* Reads size bytes (a multiple of 16) to where may not be aligned */
static void GetUnaligned(void *ls, uint64_t ea, uint32_t size)
{
    uint8_t *p = (uint8_t *)ls;

    while (size) {
        const uint32_t n = size < WINDOW_BYTES ? size : WINDOW_BYTES;
        Get(window, ea, n);
        memcpy(p, window, n);
        p += n;
        ea += n;
        size -= n;
    }
}

/******************************** Mixing **********************************/

/* Calls a mixing function for frames from pbuffer to pbufmax, as many at a
   time as fit in the window */
static void MixWindowed(LPMIXINTERFACE mix, MODCHANNEL *chn, int *pbuffer, int *pbufmax,
                        const PS3ModPlug_Channel *record)
{
    const int frame_bytes = ((chn->dwFlags & CHN_16BIT) ? 2 : 1) * ((chn->dwFlags & CHN_STEREO) ? 2 : 1);
    const int64_t window_frames = WINDOW_BYTES / frame_bytes - TAPS_BEFORE - TAPS_AFTER - 16;
    const uint32_t sample_ea = (uint32_t)(uintptr_t)chn->pCurrentSample;
    signed char *const saved = chn->pCurrentSample;

    while (pbuffer < pbufmax) {
        int64_t frames = (pbufmax - pbuffer) / 2;
        const int64_t inc = chn->nInc;
        const int64_t abs_inc = inc < 0 ? -inc : inc;
        int64_t pos_first, pos_last, lo, hi;
        uint8_t *where;

        if (abs_inc && frames > 1 && (frames - 1) * abs_inc >= (window_frames << 16)) {
            frames = (window_frames << 16) / abs_inc + 1;
            if (frames < 1) {
                frames = 1;
            }
        }
        pos_first = (int64_t)chn->nPos;
        pos_last = (int64_t)chn->nPos + (((int64_t)chn->nPosLo + (frames - 1) * inc) >> 16);
        lo = (pos_first < pos_last ? pos_first : pos_last) - TAPS_BEFORE;
        hi = (pos_first < pos_last ? pos_last : pos_first) + TAPS_AFTER;

        where = Load((int64_t)sample_ea + lo * frame_bytes, (int64_t)sample_ea + hi * frame_bytes,
                     record->readable_start, record->readable_end);
        /* The function reads the frame at nPos from pCurrentSample +
           nPos * frame_bytes */
        chn->pCurrentSample = (signed char *)(where - lo * frame_bytes);
        mix(chn, pbuffer, pbuffer + frames * 2);
        chn->pCurrentSample = saved;
        pbuffer += frames * 2;
    }
}

/* CSoundFile::CreateStereoMix(), for the channels in records[], into
   mix_buffer; without reverb or rear channels */
static UINT CreateStereoMix(int count)
{
    LPLONG pOfsL, pOfsR;
    DWORD nchused, nchmixed;

    if (!count) return 0;
    nchused = nchmixed = 0;
    for (UINT nChn = 0; nChn < control.count; nChn++)
    {
        PS3ModPlug_Channel *const record = &records[nChn];
        MODCHANNEL *const pChannel = &channel;
        const LPMIXINTERFACE *pMixFuncTable;
        UINT nFlags;
        LONG nSmpCount;
        int nsamples;
        int *pbuffer;

        memcpy(pChannel, record->mix, PS3MODPLUG_MIX_BYTES);
        pChannel->nNewRightVol = record->new_right_vol;
        pChannel->nNewLeftVol = record->new_left_vol;
        pChannel->nFadeOutVol = record->fade_out_vol;

        if (!pChannel->pCurrentSample) continue;
        pOfsR = &gnDryROfsVol;
        pOfsL = &gnDryLOfsVol;
        nFlags = 0;
        if (pChannel->dwFlags & CHN_16BIT) nFlags |= MIXNDX_16BIT;
        if (pChannel->dwFlags & CHN_STEREO) nFlags |= MIXNDX_STEREO;
#ifndef NO_FILTER
        if (pChannel->dwFlags & CHN_FILTER) nFlags |= MIXNDX_FILTER;
#endif
        if (!(pChannel->dwFlags & CHN_NOIDO))
        {
            // use hq-fir mixer?
            if ((CSoundFile::gdwSoundSetup & (SNDMIX_HQRESAMPLER|SNDMIX_ULTRAHQSRCMODE)) ==
                (SNDMIX_HQRESAMPLER|SNDMIX_ULTRAHQSRCMODE))
                nFlags += MIXNDX_FIRSRC;
            else if ((CSoundFile::gdwSoundSetup & (SNDMIX_HQRESAMPLER)) == SNDMIX_HQRESAMPLER)
                nFlags += MIXNDX_SPLINESRC;
            else
                nFlags += MIXNDX_LINEARSRC; // use
        }
        if ((nFlags < 0x40) && (pChannel->nLeftVol == pChannel->nRightVol)
         && ((!pChannel->nRampLength) || (pChannel->nLeftRamp == pChannel->nRightRamp)))
        {
            pMixFuncTable = gpFastMixFunctionTable;
        } else
        {
            pMixFuncTable = gpMixFunctionTable;
        }
        nsamples = count;
        pbuffer = mix_buffer;
        nchused++;
        ////////////////////////////////////////////////////
    SampleLooping:
        UINT nrampsamples = nsamples;
        if (pChannel->nRampLength > 0)
        {
            if ((LONG)nrampsamples > pChannel->nRampLength) nrampsamples = pChannel->nRampLength;
        }
        if ((nSmpCount = GetSampleCount(pChannel, nrampsamples)) <= 0)
        {
            // Stopping the channel
            pChannel->pCurrentSample = NULL;
            pChannel->nLength = 0;
            pChannel->nPos = 0;
            pChannel->nPosLo = 0;
            pChannel->nRampLength = 0;
            X86_EndChannelOfs(pChannel, pbuffer, nsamples);
            *pOfsR += pChannel->nROfs;
            *pOfsL += pChannel->nLOfs;
            pChannel->nROfs = pChannel->nLOfs = 0;
            pChannel->dwFlags &= ~CHN_PINGPONGFLAG;
            memcpy(record->mix, pChannel, PS3MODPLUG_MIX_BYTES);
            continue;
        }
        // Should we mix this channel ?
        UINT naddmix;
        if (((nchmixed >= control.max_mix_channels) && (!(CSoundFile::gdwSoundSetup & SNDMIX_DIRECTTODISK)))
         || ((!pChannel->nRampLength) && (!(pChannel->nLeftVol|pChannel->nRightVol))))
        {
            LONG delta = (pChannel->nInc * (LONG)nSmpCount) + (LONG)pChannel->nPosLo;
            pChannel->nPosLo = delta & 0xFFFF;
            pChannel->nPos += (delta >> 16);
            pChannel->nROfs = pChannel->nLOfs = 0;
            pbuffer += nSmpCount*2;
            naddmix = 0;
        } else
        // Do mixing
        {
            // Choose function for mixing
            LPMIXINTERFACE pMixFunc;
            pMixFunc = (pChannel->nRampLength) ? pMixFuncTable[nFlags|MIXNDX_RAMP] : pMixFuncTable[nFlags];
            int *pbufmax = pbuffer + (nSmpCount*2);
            pChannel->nROfs = - *(pbufmax-2);
            pChannel->nLOfs = - *(pbufmax-1);
            MixWindowed(pMixFunc, pChannel, pbuffer, pbufmax, record);
            pChannel->nROfs += *(pbufmax-2);
            pChannel->nLOfs += *(pbufmax-1);
            pbuffer = pbufmax;
            naddmix = 1;

        }
        nsamples -= nSmpCount;
        if (pChannel->nRampLength)
        {
            pChannel->nRampLength -= nSmpCount;
            if (pChannel->nRampLength <= 0)
            {
                pChannel->nRampLength = 0;
                pChannel->nRightVol = pChannel->nNewRightVol;
                pChannel->nLeftVol = pChannel->nNewLeftVol;
                pChannel->nRightRamp = pChannel->nLeftRamp = 0;
                if ((pChannel->dwFlags & CHN_NOTEFADE) && (!(pChannel->nFadeOutVol)))
                {
                    pChannel->nLength = 0;
                    pChannel->pCurrentSample = NULL;
                }
            }
        }
        if (nsamples > 0) goto SampleLooping;
        nchmixed += naddmix;
        memcpy(record->mix, pChannel, PS3MODPLUG_MIX_BYTES);
    }
    return nchused;
}

static void DoJob(void)
{
    const uint32_t frames = control.frames <= PS3MODPLUG_MAX_FRAMES ? control.frames : PS3MODPLUG_MAX_FRAMES;
    const uint32_t count = control.count <= PS3MODPLUG_MAX_CHANNELS ? control.count : PS3MODPLUG_MAX_CHANNELS;

    control.count = count;
    CSoundFile::gdwSoundSetup = control.sound_setup;
    gnDryROfsVol = control.dry_rofs;
    gnDryLOfsVol = control.dry_lofs;
    if (count) {
        Get(records, control.channels, count * sizeof(PS3ModPlug_Channel));
    }
    X86_StereoFill(mix_buffer, frames, &gnDryROfsVol, &gnDryLOfsVol);
    done.used = CreateStereoMix((int)frames);
    if (count) {
        Put(records, control.channels, count * sizeof(PS3ModPlug_Channel));
    }
    Put(mix_buffer, control.mix, (frames * 2 * sizeof(int) + 15) & ~15U);
    done.dry_rofs = gnDryROfsVol;
    done.dry_lofs = gnDryLOfsVol;
}

int cellSpursTaskMain(qword argTask, uint64_t argTaskset)
{
    const uint64_t control_ea = spu_extract((vec_ullong2)argTask, 0);
    const uint64_t done_ea = spu_extract((vec_ullong2)argTask, 1);

    (void)argTaskset;
    for (;;) {
        cellSpursWaitSignal();
        Get(&control, control_ea, sizeof(control));
        if (control.quit) {
            break;
        }
        if (done.status != PS3MODPLUG_STATUS_READY) {
            GetUnaligned(CzCUBICSPLINE::lut, control.spline, PS3MODPLUG_SPLINE_BYTES);
            GetUnaligned(CzWINDOWEDFIR::lut, control.fir, PS3MODPLUG_FIR_BYTES);
            done.status = PS3MODPLUG_STATUS_READY;
        }
        while (done.done != control.submitted) {
            DoJob();
            ++done.done;
            Put(&done, done_ea, sizeof(done));
            Get(&control, control_ea, sizeof(control));
        }
        Put(&done, done_ea, sizeof(done));
    }
    return 0;
}
