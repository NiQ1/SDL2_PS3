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

/* The PPU side of the SPU Opus decoder (see ps3opus.h).

   Each stream gets its own SPURS task (all of them in one taskset), which
   keeps libopus's decoder in its local store. Packets are split into their
   frames here, with libopus's parser, and the frames are given to the task,
   which decodes them in the background, a few packets ahead of the audio
   being taken, and goes back to waiting when there are none. */

#include <stdlib.h>
#include <string.h>
#include <sys/timer.h>
#include <cell/spurs.h>
#include <ppu_intrinsics.h>

#include <opus.h>

#include "ps3opus.h"
#include "ps3opus_spu_compiled.h"

#define PS3OPUS_PRIORITY   2    /* SPURS priority, after SDL's own audio work, as SDL_mixer's other decoders */
#define PS3OPUS_CONTENTION 2    /* streams decoded at once at most */
#define PS3OPUS_TIMEOUT_US 2000000
#define PS3OPUS_POLL_US    100
#define PS3OPUS_LS_SIZE    0x40000
#define PS3OPUS_FRAME_ROOM ((PS3OPUS_MAX_FRAME_BYTES + 15) & ~15)

/* A packet queued */
typedef struct
{
    uint32_t last;      /* the frame count once its last frame is done */
    int samples;
    float *out;
    int out_room;       /* samples it has room for */
} PS3Opus_Packet;

struct PS3Opus_Decoder
{
    int channels;
    PS3Opus_Control *control;
    PS3Opus_Done *done;
    PS3Opus_Desc *ring;
    uint8_t *frames;    /* PS3OPUS_RING frames of PS3OPUS_FRAME_ROOM bytes */
    PS3Opus_Packet packets[PS3OPUS_PACKETS];
    uint32_t packets_queued;
    uint32_t packets_taken;

    CellSpursTaskset2 *taskset; /* shared by all the streams */
    CellSpursTaskId task;
    void *context;
    int task_started;

    uint32_t taken;     /* frames whose audio was taken */
    int reset_next;
};

/* All the streams' tasks are in one taskset, which is there while any
   stream is open */
static CellSpurs *shared_spurs;
static CellSpursTaskset2 *shared_taskset;
static int shared_users;
static volatile int shared_lock;

static void LockShared(void)
{
    while (__sync_lock_test_and_set(&shared_lock, 1)) {
        sys_timer_usleep(10);
    }
}

static void UnlockShared(void)
{
    __sync_lock_release(&shared_lock);
}

static CellSpursTaskset2 *UseTaskset(CellSpurs *spurs)
{
    CellSpursTaskset2 *taskset = NULL;

    LockShared();
    if (shared_users == 0) {
        CellSpursTasksetAttribute2 attr;

        shared_taskset = (CellSpursTaskset2 *)memalign(CELL_SPURS_TASKSET2_ALIGN, sizeof(CellSpursTaskset2));
        if (shared_taskset) {
            cellSpursTasksetAttribute2Initialize(&attr);
            attr.name = "SDL_mixer Opus";
            memset(attr.priority, PS3OPUS_PRIORITY, sizeof(attr.priority));
            attr.maxContention = PS3OPUS_CONTENTION;
            if (cellSpursCreateTaskset2(spurs, shared_taskset, &attr) == CELL_OK) {
                shared_spurs = spurs;
            } else {
                free(shared_taskset);
                shared_taskset = NULL;
            }
        }
    }
    /* SDL keeps the same SPURS instance while anything uses it */
    if (shared_taskset && shared_spurs == spurs) {
        ++shared_users;
        taskset = shared_taskset;
    }
    UnlockShared();
    return taskset;
}

static void DoneWithTaskset(void)
{
    LockShared();
    if (--shared_users == 0) {
        cellSpursShutdownTaskset((CellSpursTaskset *)shared_taskset);
        cellSpursJoinTaskset((CellSpursTaskset *)shared_taskset);
        free(shared_taskset);
        shared_taskset = NULL;
        shared_spurs = NULL;
    }
    UnlockShared();
}

/* Which parts of the local store a task's context save keeps: its
   writable data (with the decoder state) and its stack */
static int GetSaveLsPattern(const uint8_t *elf, CellSpursTaskLsPattern *pattern)
{
    CellSpursTaskLsPattern part;
    uint32_t phoff;
    uint16_t phentsize, phnum, i;

    memcpy(&phoff, elf + 28, 4);
    memcpy(&phentsize, elf + 42, 2);
    memcpy(&phnum, elf + 44, 2);
    if (cellSpursTaskGenerateLsPattern(pattern, PS3OPUS_LS_SIZE - PS3OPUS_STACK, PS3OPUS_STACK) != CELL_OK) {
        return 0;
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
            return 0;
        }
        pattern->u64[0] |= part.u64[0];
        pattern->u64[1] |= part.u64[1];
    }
    return 1;
}

static int Signal(PS3Opus_Decoder *d)
{
    __sync();
    if (cellSpursSendSignal((CellSpursTaskset *)d->taskset, d->task) != CELL_OK) {
        return PS3OPUS_ERROR_SPU;
    }
    return 0;
}

static void StopTask(PS3Opus_Decoder *d)
{
    if (d->task_started) {
        int exit_code, waited = 0;

        d->control->quit = 1;
        Signal(d);
        while (cellSpursTryJoinTask2(d->taskset, d->task, &exit_code) != CELL_OK) {
            if (waited >= PS3OPUS_TIMEOUT_US) {
                /* It never ran: leave everything it uses (and the taskset)
                   rather than wait forever */
                d->taskset = NULL;
                d->context = NULL;
                d->control = NULL;
                d->done = NULL;
                d->ring = NULL;
                d->frames = NULL;
                memset(d->packets, 0, sizeof(d->packets));
                break;
            }
            sys_timer_usleep(PS3OPUS_POLL_US);
            waited += PS3OPUS_POLL_US;
        }
        d->task_started = 0;
    }
    if (d->taskset) {
        DoneWithTaskset();
        d->taskset = NULL;
    }
}

void PS3Opus_Close(PS3Opus_Decoder *d)
{
    int i;

    if (!d) {
        return;
    }
    StopTask(d);
    free(d->context);
    free(d->control);
    free(d->done);
    free(d->ring);
    free(d->frames);
    for (i = 0; i < PS3OPUS_PACKETS; ++i) {
        free(d->packets[i].out);
    }
    free(d);
}

static int StartTask(PS3Opus_Decoder *d, CellSpurs *spurs)
{
    CellSpursTaskAttribute2 task_attr;
    CellSpursTaskArgument args;
    uint32_t context_size;
    int waited = 0;

    d->taskset = UseTaskset(spurs);
    if (!d->taskset) {
        return PS3OPUS_ERROR_SPU;
    }

    cellSpursTaskAttribute2Initialize(&task_attr);
    if (!GetSaveLsPattern(PS3Opus_SPUProgram, &task_attr.lsPattern) ||
        cellSpursTaskGetContextSaveAreaSize(&context_size, &task_attr.lsPattern) != CELL_OK) {
        return PS3OPUS_ERROR_SPU;
    }
    d->context = memalign(CELL_SPURS_TASK_CONTEXT_ALIGN, context_size);
    if (!d->context) {
        return PS3OPUS_ERROR_MEMORY;
    }
    task_attr.sizeContext = context_size;
    task_attr.eaContext = (uint64_t)(uintptr_t)d->context;
    task_attr.name = "SDL_mixer Opus";
    memset(&args, 0, sizeof(args));
    args.u64[0] = (uint64_t)(uintptr_t)d->control;
    args.u64[1] = (uint64_t)(uintptr_t)d->done;
    if (cellSpursCreateTask2(d->taskset, &d->task, PS3Opus_SPUProgram, &args, &task_attr) != CELL_OK) {
        return PS3OPUS_ERROR_SPU;
    }
    d->task_started = 1;

    /* It sets up the decoder and says whether it fits */
    if (Signal(d) < 0) {
        return PS3OPUS_ERROR_SPU;
    }
    while (((volatile PS3Opus_Done *)d->done)->status == PS3OPUS_STATUS_STARTING) {
        if (waited >= PS3OPUS_TIMEOUT_US) {
            return PS3OPUS_ERROR_SPU;
        }
        sys_timer_usleep(PS3OPUS_POLL_US);
        waited += PS3OPUS_POLL_US;
    }
    __lwsync();
    if (d->done->status != PS3OPUS_STATUS_READY) {
        return PS3OPUS_ERROR_UNSUPPORTED;
    }
    return 0;
}

PS3Opus_Decoder *PS3Opus_Open(struct CellSpurs *spurs, int channels, int gain, int *error)
{
    PS3Opus_Decoder *d;
    int result;

    if (channels < 1 || channels > PS3OPUS_MAX_CHANNELS) {
        *error = PS3OPUS_ERROR_UNSUPPORTED;
        return NULL;
    }
    d = (PS3Opus_Decoder *)calloc(1, sizeof(*d));
    if (!d) {
        *error = PS3OPUS_ERROR_MEMORY;
        return NULL;
    }
    d->channels = channels;
    d->control = (PS3Opus_Control *)memalign(128, sizeof(PS3Opus_Control));
    d->done = (PS3Opus_Done *)memalign(128, sizeof(PS3Opus_Done));
    d->ring = (PS3Opus_Desc *)memalign(128, PS3OPUS_RING * sizeof(PS3Opus_Desc));
    d->frames = (uint8_t *)memalign(128, PS3OPUS_RING * PS3OPUS_FRAME_ROOM);
    if (!d->control || !d->done || !d->ring || !d->frames) {
        PS3Opus_Close(d);
        *error = PS3OPUS_ERROR_MEMORY;
        return NULL;
    }
    memset(d->control, 0, sizeof(*d->control));
    memset(d->done, 0, sizeof(*d->done));
    memset(d->ring, 0, PS3OPUS_RING * sizeof(PS3Opus_Desc));
    d->control->ring = (uint64_t)(uintptr_t)d->ring;
    d->control->channels = (uint32_t)channels;
    /* Clamped as opusfile does */
    d->control->gain = gain < -32768 ? -32768 : (gain > 32767 ? 32767 : gain);
    d->reset_next = 1;

    result = StartTask(d, spurs);
    if (result < 0) {
        PS3Opus_Close(d);
        *error = result;
        return NULL;
    }
    *error = 0;
    return d;
}

/* Queues a frame for the SPU */
static void QueueFrame(PS3Opus_Decoder *d, const unsigned char *data, int bytes, int toc,
                       int samples, float *out, int flags)
{
    const uint32_t n = d->control->submitted;
    const int slot = (int)(n % PS3OPUS_RING);
    PS3Opus_Desc *desc = &d->ring[slot];
    uint8_t *frame = d->frames + slot * PS3OPUS_FRAME_ROOM;

    memset(desc, 0, sizeof(*desc));
    if (data && bytes > 0) {
        memcpy(frame, data, (size_t)bytes);
    }
    desc->frame = (uint64_t)(uintptr_t)frame;
    desc->out = (uint64_t)(uintptr_t)out;
    desc->bytes = (uint16_t)bytes;
    desc->samples = (uint16_t)samples;
    desc->toc = (uint8_t)toc;
    desc->flags = (uint8_t)flags;
    if (d->reset_next) {
        desc->flags |= PS3OPUS_DESC_RESET;
        d->reset_next = 0;
    }
    d->control->submitted = n + 1;
}

int PS3Opus_Decode(PS3Opus_Decoder *d, const unsigned char *packet, int bytes)
{
    const unsigned char *frames[48];
    opus_int16 sizes[48];
    unsigned char toc;
    PS3Opus_Packet *p;
    int samples, count, frame_samples, parsed, i;

    samples = (bytes > 0) ? opus_packet_get_nb_samples(packet, bytes, 48000) : -1;
    if (samples <= 0 || samples > 120 * 48) {
        return PS3OPUS_ERROR_PACKET;
    }
    count = opus_packet_parse(packet, bytes, &toc, frames, sizes, NULL);
    frame_samples = opus_packet_get_samples_per_frame(packet, 48000);
    parsed = (count > 0 && count * frame_samples == samples);
    if (!parsed) {
        /* Broken: silence, in pieces the SPU takes */
        frame_samples = PS3OPUS_MAX_FRAME;
        count = (samples + frame_samples - 1) / frame_samples;
    }
    if (d->packets_queued - d->packets_taken >= PS3OPUS_PACKETS ||
        d->control->submitted + (uint32_t)count - d->taken > PS3OPUS_RING) {
        return PS3OPUS_FULL;
    }

    p = &d->packets[d->packets_queued % PS3OPUS_PACKETS];
    if (p->out_room < samples) {
        float *out = (float *)memalign(128, (size_t)samples * d->channels * sizeof(float));
        if (!out) {
            return PS3OPUS_ERROR_MEMORY;
        }
        free(p->out);
        p->out = out;
        p->out_room = samples;
    }
    p->samples = samples;
    for (i = 0; i < count; ++i) {
        const int offset = i * frame_samples;
        if (parsed && sizes[i] <= PS3OPUS_MAX_FRAME_BYTES) {
            QueueFrame(d, frames[i], sizes[i], packet[0], frame_samples, p->out + offset * d->channels, 0);
        } else {
            const int n = (samples - offset < frame_samples) ? samples - offset : frame_samples;
            QueueFrame(d, NULL, 0, packet[0], n, p->out + offset * d->channels, PS3OPUS_DESC_SILENCE);
        }
    }
    p->last = d->control->submitted;
    ++d->packets_queued;

    __lwsync(); /* the frames and their descriptors before the count */
    return (Signal(d) < 0) ? PS3OPUS_ERROR_SPU : PS3OPUS_QUEUED;
}

/* Waits until the SPU has done count frames */
static int WaitDone(PS3Opus_Decoder *d, uint32_t count)
{
    int waited = 0;

    while ((int32_t)(((volatile PS3Opus_Done *)d->done)->done - count) < 0) {
        if (waited >= PS3OPUS_TIMEOUT_US) {
            return PS3OPUS_ERROR_SPU;
        }
        sys_timer_usleep(PS3OPUS_POLL_US);
        waited += PS3OPUS_POLL_US;
    }
    __lwsync(); /* the audio is read after the SPU wrote it */
    return 0;
}

int PS3Opus_GetPcm(PS3Opus_Decoder *d, const float **pcm)
{
    PS3Opus_Packet *p;
    int result;

    if (d->packets_taken == d->packets_queued) {
        return PS3OPUS_ERROR_NOTHING;
    }
    p = &d->packets[d->packets_taken % PS3OPUS_PACKETS];
    result = WaitDone(d, p->last);
    if (result < 0) {
        return result;
    }
    ++d->packets_taken;
    d->taken = p->last;
    *pcm = p->out;
    return p->samples;
}

int PS3Opus_Reset(PS3Opus_Decoder *d)
{
    const int result = WaitDone(d, d->control->submitted);

    d->taken = d->control->submitted;
    d->packets_taken = d->packets_queued;
    d->reset_next = 1;
    return result;
}

/* vi: set ts=4 sw=4 expandtab: */
