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

/* SPURS task that decodes Opus for SDL_mixer on the PS3 (see ../ps3opus.c),
   one task for each stream: libopus's own decoder (CELT and SILK), built for
   the SPU.

   The decoder state stays in the local store, where the task's context save
   keeps it while the task waits. The PPU gives the frames of each packet one
   at a time, with the packet's TOC byte, and this decodes each as
   opus_decode_native() does for the frames of a packet, into float samples,
   as opus_decode_float() gives them.

   The local store is tight: the code, the decoder state (27 KB for stereo)
   and the stack only just fit. A frame's audio is made on the stack, and
   the deepest decoding is a stereo SILK frame of 60 ms after a CELT one,
   whose start libopus makes with CELT's loss concealment: 52 KB of stack,
   measured. So most of libopus is built without inlining (see
   build_spu.bat), and SILK's downsampling and CELT's pulse table are left
   out (silk_resampler_spu.c, cwrs_spu.c), which leaves 62 KB for it. */

#include <stdlib.h> /* CELL_SPU_LS_PARAM */
#include <string.h>
#include <spu_intrinsics.h>
#include <spu_mfcio.h>
#include <cell/spurs/task.h>

/* libopus's decoder, for its static functions */
#include "../../../../../../external/opus-1.5.2/src/opus_decoder.c"

#include "../ps3opus_shared.h"

/* No heap; the stack (PS3OPUS_STACK, which takes only a number here) */
CELL_SPU_LS_PARAM(0, 62 * 1024);

#define LS_SIZE    0x40000
#define DMA_MAX    16384
#define STATE_ROOM 26976 /* opus_decoder_get_size(2), rounded up to 16 */

static PS3Opus_Control control __attribute__((aligned(128)));
static PS3Opus_Done done __attribute__((aligned(128)));
static PS3Opus_Desc desc __attribute__((aligned(16)));
static unsigned char frame[(PS3OPUS_MAX_FRAME_BYTES + 15) & ~15] __attribute__((aligned(16)));
static unsigned char state[STATE_ROOM] __attribute__((aligned(16)));
static int ready;

extern char _end[];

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

/* As opus_decoder_ctl(OPUS_RESET_STATE) */
static void ResetDecoder(OpusDecoder *st)
{
    OPUS_CLEAR((char *)&st->OPUS_DECODER_RESET_START,
               sizeof(OpusDecoder) - ((char *)&st->OPUS_DECODER_RESET_START - (char *)st));
    celt_decoder_ctl((CELTDecoder *)((char *)st + st->celt_dec_offset), OPUS_RESET_STATE);
    silk_ResetDecoder((char *)st + st->silk_dec_offset);
    st->stream_channels = st->channels;
    st->frame_size = st->Fs / 400;
}

/* Decodes the frame in desc into pcm, as opus_decode_native() does each
   frame of a packet */
static int DecodeFrame(OpusDecoder *st, float *pcm)
{
    const unsigned char toc = desc.toc;
    const int samples = opus_packet_get_samples_per_frame(&toc, 48000);

    if (samples != desc.samples || desc.bytes > PS3OPUS_MAX_FRAME_BYTES) {
        return OPUS_INVALID_PACKET;
    }
    st->mode = opus_packet_get_mode(&toc);
    st->bandwidth = opus_packet_get_bandwidth(&toc);
    st->frame_size = samples;
    st->stream_channels = opus_packet_get_nb_channels(&toc);
    if (desc.bytes) {
        Get(frame, desc.frame, (desc.bytes + 15) & ~15U);
    }
    return opus_decode_frame(st, frame, desc.bytes, pcm, samples, 0);
}

static void DoFrame(OpusDecoder *st)
{
    const uint32_t bytes = (uint32_t)desc.samples * control.channels * sizeof(float);
    float *pcm = (float *)__builtin_alloca((bytes + 15) & ~15U);
    int result = OPUS_INVALID_PACKET;

    if (desc.flags & PS3OPUS_DESC_RESET) {
        ResetDecoder(st);
    }
    if (desc.samples > PS3OPUS_MAX_FRAME) {
        desc.result = OPUS_INVALID_PACKET;
        return;
    }
    if (!(desc.flags & PS3OPUS_DESC_SILENCE)) {
        result = DecodeFrame(st, pcm);
    }
    if (result != desc.samples) {
        memset(pcm, 0, bytes); /* broken: silence */
    }
    Put(pcm, desc.out, (bytes + 15) & ~15U);
    desc.result = (int16_t)result;
}

int cellSpursTaskMain(qword argTask, uint64_t argTaskset)
{
    const uint64_t control_ea = spu_extract((vec_ullong2)argTask, 0);
    const uint64_t done_ea = spu_extract((vec_ullong2)argTask, 1);
    OpusDecoder *st = (OpusDecoder *)state;

    (void)argTaskset;

    for (;;) {
        cellSpursWaitSignal();
        Get(&control, control_ea, sizeof(control));
        if (control.quit) {
            break;
        }

        if (!ready) {
            done.state_needed = (uint32_t)opus_decoder_get_size((int)control.channels);
            done.state_room = sizeof(state);
            if (control.channels < 1 || control.channels > PS3OPUS_MAX_CHANNELS ||
                done.state_needed > sizeof(state) ||
                (uintptr_t)_end > LS_SIZE - PS3OPUS_STACK ||
                opus_decoder_init(st, 48000, (int)control.channels) != OPUS_OK) {
                done.status = PS3OPUS_STATUS_NO_ROOM;
                Put(&done, done_ea, sizeof(done));
                continue;
            }
            st->decode_gain = control.gain;
            ready = 1;
            done.status = PS3OPUS_STATUS_READY;
        }

        while (done.done != control.submitted) {
            const uint64_t desc_ea = control.ring + (done.done % PS3OPUS_RING) * sizeof(PS3Opus_Desc);

            Get(&desc, desc_ea, sizeof(desc));
            DoFrame(st);
            Put(&desc, desc_ea, sizeof(desc));
            ++done.done;
            Put(&done, done_ea, sizeof(done));

            /* Give way to more important work, such as SDL's mixing */
            if (done.done != control.submitted &&
                (cellSpursTaskPoll() & CELL_SPURS_TASK_POLL_FOUND_WORKLOAD)) {
                cellSpursYield();
            }
            Get(&control, control_ea, sizeof(control));
        }
        Put(&done, done_ea, sizeof(done));
    }
    return 0;
}

/* vi: set ts=4 sw=4 expandtab: */
