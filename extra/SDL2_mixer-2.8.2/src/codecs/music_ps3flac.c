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

#ifdef MUSIC_FLAC_PS3FLAC

/* FLAC playback on the PS3 with a decoder that runs on an SPU
   (PS3/prx/flac/spu/ps3flac.spu.c, which is in flac.sprx, loaded when
   it's first used), in SDL's SPURS instance (SDL_PS3AcquireSPURS()), the way
   music_ps3adec.c plays MP3 with the firmware's decoder: the frames are
   found here and given to the decoder one at a time, a few ahead of the
   audio being played. libFLAC, in the same module, is only used for the
   files this doesn't take.

   FLAC frames don't say how long they are, so the next frame is found by
   its header: the sync code, a header that makes sense for the stream, a
   good CRC-8, and the sample number that follows on from the frame before.
   Frames don't depend on each other, so seeking only needs the frame the
   target is in, which is found by halving the file by the frames' sample
   numbers. The SPU decodes each frame, checks its CRC-16, and gives the
   audio as 16-bit samples the way music_flac.c makes them from libFLAC's.
   Loop tags and the other tags are those music_flac.c reads.

   Ogg FLAC, 3 channels (which music_flac.c mixes down), more than 24 bits
   and streams that need more of the SPU's local store than there is are
   left to music_flac.c, as is everything when the hint
   SDL_MIXER_PS3_SPU_DECODING is "0". */

#include "music_ps3flac.h"
#include "music_ps3adec.h" /* SDL_MIXER_HINT_PS3_SPU_DECODING */
#include "utils.h"

#include "SDL_hints.h"
#include "SDL_loadso.h"
#include "SDL_system.h"

#include <stdlib.h>
#include <sys/timer.h>
#include <cell/spurs.h>
#include <ppu_intrinsics.h>

#include "ps3flac_shared.h"

#define FLAC_MODULE      "flac.sprx"
#define FLAC_PRIORITY    2       /* SPURS priority, after SDL's own audio work */
#define FLAC_CONTENTION  2       /* streams decoded at once at most */
#define FLAC_TIMEOUT_US  2000000
#define FLAC_POLL_US     100
#define FLAC_LS_SIZE     0x40000
#define FLAC_SEEK_LINEAR (64 * 1024) /* bytes looked through frame by frame when seeking */
#define FLAC_MAX_HEADER  16

/* A frame header */
typedef struct
{
    int length;        /* bytes, with the CRC-8 */
    int blocksize;
    int assignment;
    int bps;
    Sint64 pos;        /* of its first sample */
} FrameHeader;

/* A frame the decoder has */
typedef struct
{
    Sint64 pos;
    int blocksize;
    SDL_bool last;     /* the last in the file */
} QueuedFrame;

typedef struct
{
    SDL_RWops *src;
    int freesrc;
    int play_count;
    int volume;
    Mix_MusicMetaTags tags;
    SDL_AudioStream *stream;

    /* The stream */
    int rate;
    int channels;
    int bps;
    int min_blocksize;
    int max_blocksize;
    int min_framesize;
    int max_bytes;         /* bytes a frame can take */
    SDL_bool variable;     /* numbered by sample rather than by frame */
    Sint64 total;          /* samples */
    Sint64 first_frame;    /* where it is in the file */
    Sint64 file_end;
    int loop;
    Sint64 loop_start;
    Sint64 loop_end;
    Sint64 loop_len;

    /* Reading it */
    Uint8 *buffer;
    int buffer_size;
    Sint64 buffer_start;   /* where what's in it is in the file */
    int buffer_len;
    Sint64 next_offset;    /* the next frame to give the decoder, -1 at the end */
    FrameHeader next;

    /* The decoder */
    struct CellSpurs *spurs;
    CellSpursTaskset2 *taskset;
    CellSpursTaskId task;
    SDL_bool task_started;
    void *context;
    PS3Flac_Control *control;
    PS3Flac_Done *done;
    PS3Flac_Desc *ring;
    Uint8 *frames[PS3FLAC_RING];
    Sint16 *out[PS3FLAC_RING];
    QueuedFrame queued[PS3FLAC_RING];
    Uint32 taken;          /* frames whose audio was taken */
    Sint64 position;       /* of the next sample to play; what is before it isn't */
    SDL_bool uses_module;  /* it has a reference to flac.sprx */
} FLAC_PS3Music;

/* flac.sprx, which has the SPU decoder, is loaded the first time a stream
   uses it, and kept until Mix_Quit() (or until the last stream using it is
   freed after that), as SDL_mixer keeps the libraries it loads: a game
   that needed it once will most likely need it again, and loading a module
   takes a while */
static void *module;
static const Uint8 *module_program;
static int module_users;
static SDL_SpinLock module_lock;
static SDL_bool module_kept;

static int UseModule(void)
{
    int result = 0;

    SDL_AtomicLock(&module_lock);
    if (module_users == 0) {
        module = SDL_LoadObject(FLAC_MODULE);
        module_program = module ? (const Uint8 *)SDL_LoadFunction(module, "PS3Flac_SPUProgram") : NULL;
        if (!module_program) {
            if (module) {
                SDL_UnloadObject(module);
                module = NULL;
            }
            result = -1;
        }
    }
    if (result == 0) {
        ++module_users;
        if (!module_kept) {
            module_kept = SDL_TRUE;
            ++module_users;
        }
    }
    SDL_AtomicUnlock(&module_lock);
    return result;
}

static void DoneWithModule(void)
{
    SDL_AtomicLock(&module_lock);
    if (module_users > 0 && --module_users == 0) {
        SDL_UnloadObject(module);
        module = NULL;
        module_program = NULL;
    }
    SDL_AtomicUnlock(&module_lock);
}

/* Mix_Quit(): the module is unloaded now, or when the last music using it
   is freed */
static void FLAC_PS3_Unload(void)
{
    SDL_bool kept;

    SDL_AtomicLock(&module_lock);
    kept = module_kept;
    module_kept = SDL_FALSE;
    SDL_AtomicUnlock(&module_lock);
    if (kept) {
        DoneWithModule();
    }
}

/* All the streams' tasks are in one taskset, which is there while any
   stream is open */
static struct CellSpurs *shared_spurs;
static CellSpursTaskset2 *shared_taskset;
static int shared_users;
static SDL_SpinLock shared_lock;

static CellSpursTaskset2 *UseTaskset(struct CellSpurs *spurs)
{
    CellSpursTaskset2 *taskset = NULL;

    SDL_AtomicLock(&shared_lock);
    if (shared_users == 0) {
        CellSpursTasksetAttribute2 attr;

        shared_taskset = (CellSpursTaskset2 *)memalign(CELL_SPURS_TASKSET2_ALIGN, sizeof(CellSpursTaskset2));
        if (shared_taskset) {
            cellSpursTasksetAttribute2Initialize(&attr);
            attr.name = "SDL_mixer FLAC";
            SDL_memset(attr.priority, FLAC_PRIORITY, sizeof(attr.priority));
            attr.maxContention = FLAC_CONTENTION;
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
    SDL_AtomicUnlock(&shared_lock);
    return taskset;
}

static void DoneWithTaskset(void)
{
    SDL_AtomicLock(&shared_lock);
    if (--shared_users == 0) {
        cellSpursShutdownTaskset((CellSpursTaskset *)shared_taskset);
        cellSpursJoinTaskset((CellSpursTaskset *)shared_taskset);
        free(shared_taskset);
        shared_taskset = NULL;
        shared_spurs = NULL;
    }
    SDL_AtomicUnlock(&shared_lock);
}

/* Which parts of the local store a task's context save keeps: its
   writable data and its stack */
static SDL_bool GetSaveLsPattern(const Uint8 *elf, CellSpursTaskLsPattern *pattern)
{
    CellSpursTaskLsPattern part;
    Uint32 phoff;
    Uint16 phentsize, phnum, i;

    SDL_memcpy(&phoff, elf + 28, 4);
    SDL_memcpy(&phentsize, elf + 42, 2);
    SDL_memcpy(&phnum, elf + 44, 2);
    if (cellSpursTaskGenerateLsPattern(pattern, FLAC_LS_SIZE - PS3FLAC_STACK, PS3FLAC_STACK) != CELL_OK) {
        return SDL_FALSE;
    }
    for (i = 0; i < phnum; ++i) {
        const Uint8 *ph = elf + phoff + (Uint32)i * phentsize;
        Uint32 type, vaddr, memsz, flags, start, end;

        SDL_memcpy(&type, ph + 0, 4);
        SDL_memcpy(&vaddr, ph + 8, 4);
        SDL_memcpy(&memsz, ph + 20, 4);
        SDL_memcpy(&flags, ph + 24, 4);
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

/* Waits for the task to have done count frames */
static int WaitDone(FLAC_PS3Music *music, Uint32 count)
{
    int waited = 0;

    while ((Sint32)(((volatile PS3Flac_Done *)music->done)->done - count) < 0) {
        if (waited >= FLAC_TIMEOUT_US) {
            return Mix_SetError("music_ps3flac: the SPU decoder stopped");
        }
        sys_timer_usleep(FLAC_POLL_US);
        waited += FLAC_POLL_US;
    }
    __lwsync(); /* the audio is read after the SPU wrote it */
    return 0;
}

static int Signal(FLAC_PS3Music *music)
{
    __sync();
    if (cellSpursSendSignal((CellSpursTaskset *)music->taskset, music->task) != CELL_OK) {
        return Mix_SetError("music_ps3flac: couldn't wake the SPU decoder");
    }
    return 0;
}

static int StartTask(FLAC_PS3Music *music)
{
    CellSpursTaskAttribute2 attr;
    CellSpursTaskArgument args;
    Uint32 context_size;
    int waited = 0;

    music->taskset = UseTaskset(music->spurs);
    if (!music->taskset) {
        return Mix_SetError("music_ps3flac: couldn't make a SPURS taskset");
    }
    cellSpursTaskAttribute2Initialize(&attr);
    if (!GetSaveLsPattern(module_program, &attr.lsPattern) ||
        cellSpursTaskGetContextSaveAreaSize(&context_size, &attr.lsPattern) != CELL_OK) {
        return Mix_SetError("music_ps3flac: bad SPU program");
    }
    music->context = memalign(CELL_SPURS_TASK_CONTEXT_ALIGN, context_size);
    if (!music->context) {
        return SDL_OutOfMemory();
    }
    attr.sizeContext = context_size;
    attr.eaContext = (uint64_t)(uintptr_t)music->context;
    attr.name = "SDL_mixer FLAC";
    SDL_zero(args);
    args.u64[0] = (uint64_t)(uintptr_t)music->control;
    args.u64[1] = (uint64_t)(uintptr_t)music->done;
    if (cellSpursCreateTask2(music->taskset, &music->task, module_program, &args, &attr) != CELL_OK) {
        return Mix_SetError("music_ps3flac: couldn't make a SPURS task");
    }
    music->task_started = SDL_TRUE;

    /* It says whether the stream fits */
    if (Signal(music) < 0) {
        return -1;
    }
    while (((volatile PS3Flac_Done *)music->done)->status == PS3FLAC_STATUS_STARTING) {
        if (waited >= FLAC_TIMEOUT_US) {
            return Mix_SetError("music_ps3flac: the SPU decoder didn't start");
        }
        sys_timer_usleep(FLAC_POLL_US);
        waited += FLAC_POLL_US;
    }
    __lwsync();
    if (music->done->status != PS3FLAC_STATUS_READY) {
        return Mix_SetError("music_ps3flac: the stream needs %u bytes of SPU local store, which has %u",
                            music->done->ls_needed, music->done->ls_free);
    }
    return 0;
}

static void StopTask(FLAC_PS3Music *music)
{
    int i;

    if (music->task_started) {
        int exit_code, waited = 0;

        music->control->quit = 1;
        Signal(music);
        while (cellSpursTryJoinTask2(music->taskset, music->task, &exit_code) != CELL_OK) {
            if (waited >= FLAC_TIMEOUT_US) {
                /* It never ran: leave everything it uses (and the taskset
                   and the module) rather than wait forever */
                music->taskset = NULL;
                music->uses_module = SDL_FALSE;
                music->context = NULL;
                music->control = NULL;
                music->done = NULL;
                music->ring = NULL;
                for (i = 0; i < PS3FLAC_RING; ++i) {
                    music->frames[i] = NULL;
                    music->out[i] = NULL;
                }
                break;
            }
            sys_timer_usleep(FLAC_POLL_US);
            waited += FLAC_POLL_US;
        }
        music->task_started = SDL_FALSE;
    }
    if (music->taskset) {
        DoneWithTaskset();
        music->taskset = NULL;
    }
}

/* Reading the file: the buffer has what's at buffer_start */

/* Makes the buffer start at offset with bytes after it (fewer at the end
   of the file); returns how many there are */
static int Ensure(FLAC_PS3Music *music, Sint64 offset, int bytes)
{
    const Sint64 end = music->buffer_start + music->buffer_len;

    if (offset >= music->buffer_start && offset + bytes <= end) {
        return (int)(end - offset);
    }
    if (offset >= music->buffer_start && offset <= end) {
        const int keep = (int)(end - offset);
        SDL_memmove(music->buffer, music->buffer + (offset - music->buffer_start), (size_t)keep);
        music->buffer_len = keep;
    } else {
        if (SDL_RWseek(music->src, offset, RW_SEEK_SET) != offset) {
            music->buffer_start = offset;
            music->buffer_len = 0;
            return 0;
        }
        music->buffer_len = 0;
    }
    music->buffer_start = offset;
    while (music->buffer_len < bytes) {
        const size_t got = SDL_RWread(music->src, music->buffer + music->buffer_len, 1,
                                      (size_t)(music->buffer_size - music->buffer_len));
        if (got == 0) {
            break;
        }
        music->buffer_len += (int)got;
    }
    return music->buffer_len;
}

static Uint8 CRC8(const Uint8 *p, int bytes)
{
    Uint8 crc = 0;
    int i;

    while (bytes--) {
        crc ^= *p++;
        for (i = 0; i < 8; ++i) {
            crc = (Uint8)((crc & 0x80) ? ((crc << 1) ^ 0x07) : (crc << 1));
        }
    }
    return crc;
}

/* Whether p (with avail bytes) is a frame header that fits the stream */
static SDL_bool ParseHeader(const FLAC_PS3Music *music, const Uint8 *p, int avail, FrameHeader *h)
{
    static const int rates[12] = { 0, 88200, 176400, 192000, 8000, 16000, 22050, 24000, 32000, 44100, 48000, 96000 };
    static const int sizes[8] = { 0, 8, 12, -1, 16, 20, 24, -1 };
    const int blocksize_code = p[2] >> 4;
    const int rate_code = p[2] & 15;
    const int size_code = (p[3] >> 1) & 7;
    Uint64 number;
    int n = 4, extra, i, rate = 0;

    if (avail < 6 || p[0] != 0xFF || (p[1] & 0xFE) != 0xF8 || (p[3] & 1) ||
        ((p[1] & 1) != 0) != music->variable ||
        blocksize_code == 0 || rate_code == 15 || sizes[size_code] < 0) {
        return SDL_FALSE;
    }
    h->assignment = p[3] >> 4;
    if (h->assignment > 10 ||
        (h->assignment <= 7 ? h->assignment + 1 : 2) != music->channels) {
        return SDL_FALSE;
    }
    h->bps = sizes[size_code] ? sizes[size_code] : music->bps;
    if (h->bps != music->bps) {
        return SDL_FALSE;
    }

    /* The frame or sample number, coded like UTF-8 */
    number = p[n];
    if (number < 0x80) {
        extra = 0;
    } else if (number >= 0xC0 && number < 0xE0) {
        number &= 0x1F, extra = 1;
    } else if (number >= 0xE0 && number < 0xF0) {
        number &= 0x0F, extra = 2;
    } else if (number >= 0xF0 && number < 0xF8) {
        number &= 0x07, extra = 3;
    } else if (number >= 0xF8 && number < 0xFC) {
        number &= 0x03, extra = 4;
    } else if (number >= 0xFC && number < 0xFE) {
        number &= 0x01, extra = 5;
    } else if (number == 0xFE && music->variable) {
        number = 0, extra = 6;
    } else {
        return SDL_FALSE;
    }
    ++n;
    if (avail < n + extra + 5) {
        return SDL_FALSE;
    }
    for (i = 0; i < extra; ++i, ++n) {
        if ((p[n] & 0xC0) != 0x80) {
            return SDL_FALSE;
        }
        number = (number << 6) | (p[n] & 0x3F);
    }

    if (blocksize_code == 1) {
        h->blocksize = 192;
    } else if (blocksize_code <= 5) {
        h->blocksize = 576 << (blocksize_code - 2);
    } else if (blocksize_code == 6) {
        h->blocksize = p[n++] + 1;
    } else if (blocksize_code == 7) {
        h->blocksize = ((p[n] << 8) | p[n + 1]) + 1;
        n += 2;
    } else {
        h->blocksize = 256 << (blocksize_code - 8);
    }
    if (rate_code == 12) {
        rate = p[n++] * 1000;
    } else if (rate_code == 13) {
        rate = (p[n] << 8) | p[n + 1];
        n += 2;
    } else if (rate_code == 14) {
        rate = ((p[n] << 8) | p[n + 1]) * 10;
        n += 2;
    } else {
        rate = rates[rate_code];
    }
    if ((rate && rate != music->rate) || h->blocksize > music->max_blocksize ||
        CRC8(p, n) != p[n]) {
        return SDL_FALSE;
    }
    h->length = n + 1;

    if (music->variable) {
        h->pos = (Sint64)number;
    } else {
        /* Every frame but the last is the stream's block size */
        h->pos = (Sint64)number * (music->min_blocksize == music->max_blocksize ? music->max_blocksize : h->blocksize);
    }
    return SDL_TRUE;
}

/* The first frame header at or after from and before limit (the end of the
   file if it's negative), whose first sample is expected unless that's
   negative; its offset, or -1 */
static Sint64 FindFrame(FLAC_PS3Music *music, Sint64 from, Sint64 limit, Sint64 expected, FrameHeader *h)
{
    Sint64 o = from;

    if (limit < 0 || limit > music->file_end) {
        limit = music->file_end;
    }
    while (o < limit) {
        const int avail = Ensure(music, o, 4096 + FLAC_MAX_HEADER);
        const Uint8 *p = music->buffer + (o - music->buffer_start);
        int scan = avail - 1, i;

        if (avail < 6) {
            return -1;
        }
        if (scan > limit - o) {
            scan = (int)(limit - o);
        }
        if (scan > 4096) {
            scan = 4096;
        }
        for (i = 0; i < scan; ++i) {
            if (p[i] == 0xFF && (p[i + 1] & 0xFE) == 0xF8 &&
                ParseHeader(music, p + i, avail - i, h) &&
                (expected < 0 || h->pos == expected)) {
                return o + i;
            }
        }
        o += scan;
    }
    return -1;
}

/* Where the frame after the one at offset with header h is, as found by its
   sample number, or the end of the file if there isn't one. If the next
   frame header that follows on isn't there, the next good header (a frame
   was lost, or the stream is broken). */
static Sint64 FollowingFrame(FLAC_PS3Music *music, Sint64 offset, const FrameHeader *h, FrameHeader *next)
{
    const Sint64 from = offset + SDL_max(h->length + 2, music->min_framesize);
    const Sint64 limit = offset + music->max_bytes + 1;
    Sint64 found = FindFrame(music, from, limit, h->pos + h->blocksize, next);

    if (found < 0) {
        found = FindFrame(music, offset + h->length + 2, -1, -1, next);
        while (found >= 0 && next->pos <= h->pos) {
            found = FindFrame(music, found + 1, -1, -1, next);
        }
    }
    return found;
}

/* A frame at or after from and before limit whose next frame follows on
   from it (or that ends the stream); its offset, or -1 */
static Sint64 FindTrustedFrame(FLAC_PS3Music *music, Sint64 from, Sint64 limit, FrameHeader *h)
{
    Sint64 o = FindFrame(music, from, limit, -1, h);

    while (o >= 0) {
        FrameHeader next;
        if (h->pos + h->blocksize >= music->total ||
            FindFrame(music, o + h->length + 2, o + music->max_bytes + 1, h->pos + h->blocksize, &next) >= 0) {
            return o;
        }
        o = FindFrame(music, o + 1, limit, -1, h);
    }
    return -1;
}

/* Gives the decoder the next frames, until it has as many as it takes */
static int SendFrames(FLAC_PS3Music *music)
{
    while (music->next_offset >= 0 && music->control->submitted - music->taken < PS3FLAC_RING) {
        const Uint32 n = music->control->submitted;
        const int slot = (int)(n % PS3FLAC_RING);
        PS3Flac_Desc *desc = &music->ring[slot];
        FrameHeader following;
        const Sint64 next = FollowingFrame(music, music->next_offset, &music->next, &following);
        Sint64 bytes = ((next >= 0) ? next : music->file_end) - music->next_offset;
        int got;

        if (bytes > music->max_bytes) {
            bytes = music->max_bytes; /* longer than it can be: broken */
        }
        got = Ensure(music, music->next_offset, (int)bytes);
        if (got < bytes) {
            bytes = got;
        }
        SDL_memcpy(music->frames[slot], music->buffer + (music->next_offset - music->buffer_start), (size_t)bytes);

        SDL_zerop(desc);
        desc->frame = (uint64_t)(uintptr_t)music->frames[slot];
        desc->out = (uint64_t)(uintptr_t)music->out[slot];
        desc->bytes = (uint32_t)bytes;
        desc->header = (uint16_t)music->next.length;
        desc->blocksize = (uint16_t)music->next.blocksize;
        desc->assignment = (uint8_t)music->next.assignment;
        desc->bps = (uint8_t)music->next.bps;
        music->queued[slot].pos = music->next.pos;
        music->queued[slot].blocksize = music->next.blocksize;
        music->queued[slot].last = (next < 0) ? SDL_TRUE : SDL_FALSE;

        __lwsync(); /* the frame and its descriptor before the count */
        music->control->submitted = n + 1;
        if (Signal(music) < 0) {
            return -1;
        }

        music->next_offset = next;
        if (next >= 0) {
            music->next = following;
        }
    }
    return 0;
}

/* Plays from the sample at position; the audio already given out is
   dropped, unless it's a jump back to the loop start */
static int SeekSample(FLAC_PS3Music *music, Sint64 position, SDL_bool clear)
{
    FrameHeader h;
    Sint64 offset;

    if (position < 0) {
        position = 0;
    }
    if (position > music->total) {
        position = music->total;
    }

    /* The decoder finishes what it has, which is dropped */
    if (WaitDone(music, music->control->submitted) < 0) {
        return -1;
    }
    music->taken = music->control->submitted;

    /* Halve the file by the frames' sample numbers, then look frame by
       frame for the one the position is in */
    offset = music->first_frame;
    if (position > 0) {
        Sint64 lo = music->first_frame, hi = music->file_end;

        while (hi - lo > FLAC_SEEK_LINEAR) {
            const Sint64 mid = lo + (hi - lo) / 2;
            const Sint64 o = FindTrustedFrame(music, mid, hi, &h);
            if (o >= 0 && h.pos <= position) {
                lo = o;
            } else {
                hi = mid;
            }
        }
        offset = FindTrustedFrame(music, lo, -1, &h);
        while (offset >= 0 && h.pos + h.blocksize <= position) {
            FrameHeader next;
            const Sint64 o = FollowingFrame(music, offset, &h, &next);
            if (o < 0) {
                break;
            }
            offset = o;
            h = next;
        }
    }
    if (offset < 0 || FindFrame(music, offset, offset + 1, -1, &h) != offset) {
        offset = FindFrame(music, music->first_frame, -1, -1, &h);
    }
    music->next_offset = offset;
    music->next = h;
    music->position = position;
    if (clear) {
        SDL_AudioStreamClear(music->stream);
    }
    return 0;
}

/* Plays silence up to the sample at to */
static int PutSilence(FLAC_PS3Music *music, Sint64 to)
{
    static const Sint16 silence[1024];

    while (music->position < to) {
        const Sint64 frames = SDL_min(to - music->position, (Sint64)(SDL_arraysize(silence) / music->channels));
        if (SDL_AudioStreamPut(music->stream, silence, (int)frames * music->channels * (int)sizeof(Sint16)) < 0) {
            return -1;
        }
        music->position += frames;
    }
    return 0;
}

/* Takes the audio of the oldest frame the decoder has, and plays what of
   it comes after any seek's target and before the end (or the loop's end,
   when it then seeks back to the loop's start). Lost frames are played as
   silence, as libFLAC does, but a broken frame at the end of the file is
   dropped (the file was cut short), as libFLAC does too. */
static int TakeFrame(FLAC_PS3Music *music)
{
    const int slot = (int)(music->taken % PS3FLAC_RING);
    const QueuedFrame q = music->queued[slot];
    Sint64 from = q.pos, to = q.pos + q.blocksize;
    SDL_bool looped = SDL_FALSE;

    if (WaitDone(music, music->taken + 1) < 0) {
        return -1;
    }
    ++music->taken;

    if (q.last && music->ring[slot].result != PS3FLAC_RESULT_OK) {
        return 0;
    }
    if (from < music->position) {
        from = music->position; /* not played twice */
    }
    if (to > music->total) {
        to = music->total;
    }
    if (music->loop && music->play_count != 1 && to >= music->loop_end) {
        to = music->loop_end;
        looped = SDL_TRUE;
    }
    if (from > music->position) {
        if (PutSilence(music, SDL_min(from, to)) < 0) {
            return -1;
        }
    }
    if (to > from) {
        const Sint16 *samples = music->out[slot] + (from - q.pos) * music->channels;
        const int count = (int)(to - from) * music->channels;

        if (SDL_AudioStreamPut(music->stream, samples, count * (int)sizeof(Sint16)) < 0) {
            return -1;
        }
        music->position = to;
    }
    if (looped) {
        if (music->play_count > 0) {
            --music->play_count;
        }
        return SeekSample(music, music->loop_start, SDL_FALSE);
    }
    return 0;
}

static void FLAC_PS3_Delete(void *context)
{
    FLAC_PS3Music *music = (FLAC_PS3Music *)context;
    int i;

    StopTask(music);
    if (music->uses_module) {
        DoneWithModule();
    }
    if (music->spurs) {
        SDL_PS3ReleaseSPURS();
    }
    free(music->context);
    free(music->control);
    free(music->done);
    free(music->ring);
    for (i = 0; i < PS3FLAC_RING; ++i) {
        free(music->frames[i]);
        free(music->out[i]);
    }
    SDL_free(music->buffer);
    if (music->stream) {
        SDL_FreeAudioStream(music->stream);
    }
    meta_tags_clear(&music->tags);
    if (music->freesrc) {
        SDL_RWclose(music->src);
    }
    SDL_free(music);
}

/* Loop tags and other tags, as music_flac.c reads them */
static void ReadComments(FLAC_PS3Music *music, const Uint8 *p, Uint32 size)
{
    SDL_bool is_loop_length = SDL_FALSE;
    Uint32 vendor, count, i, pos;

    if (size < 8) {
        return;
    }
    vendor = SDL_SwapLE32(*(const Uint32 *)p);
    if (vendor > size - 8) {
        return;
    }
    pos = 4 + vendor;
    count = SDL_SwapLE32(*(const Uint32 *)(p + pos));
    pos += 4;
    for (i = 0; i < count && pos + 4 <= size; i++) {
        const Uint32 length = SDL_SwapLE32(*(const Uint32 *)(p + pos));
        char *param, *argument, *value;

        pos += 4;
        if (length > size - pos) {
            break;
        }
        param = (char *)SDL_malloc(length + 1);
        if (!param) {
            break;
        }
        SDL_memcpy(param, p + pos, length);
        param[length] = '\0';
        pos += length;

        argument = param;
        value = SDL_strchr(param, '=');
        if (value == NULL) {
            value = param + SDL_strlen(param);
        } else {
            *(value++) = '\0';
        }

        /* Want to match LOOP-START, LOOP_START, etc. Remove - or _ from
         * string if it is present at position 4. */
        if (_Mix_IsLoopTag(argument) && ((argument[4] == '_') || (argument[4] == '-'))) {
            SDL_memmove(argument + 4, argument + 5, SDL_strlen(argument) - 4);
        }

        if (SDL_strcasecmp(argument, "LOOPSTART") == 0)
            music->loop_start = _Mix_ParseTime(value, music->rate);
        else if (SDL_strcasecmp(argument, "LOOPLENGTH") == 0) {
            music->loop_len = SDL_strtoll(value, NULL, 10);
            is_loop_length = SDL_TRUE;
        } else if (SDL_strcasecmp(argument, "LOOPEND") == 0) {
            music->loop_end = _Mix_ParseTime(value, music->rate);
            is_loop_length = SDL_FALSE;
        } else if (SDL_strcasecmp(argument, "TITLE") == 0) {
            meta_tags_set(&music->tags, MIX_META_TITLE, value);
        } else if (SDL_strcasecmp(argument, "ARTIST") == 0) {
            meta_tags_set(&music->tags, MIX_META_ARTIST, value);
        } else if (SDL_strcasecmp(argument, "ALBUM") == 0) {
            meta_tags_set(&music->tags, MIX_META_ALBUM, value);
        } else if (SDL_strcasecmp(argument, "COPYRIGHT") == 0) {
            meta_tags_set(&music->tags, MIX_META_COPYRIGHT, value);
        }
        SDL_free(param);
    }

    if (is_loop_length) {
        music->loop_end = music->loop_start + music->loop_len;
    } else {
        music->loop_len = music->loop_end - music->loop_start;
    }

    /* Ignore invalid loop tag */
    if (music->loop_start < 0 || music->loop_len < 0 || music->loop_end < 0) {
        music->loop_start = 0;
        music->loop_len = 0;
        music->loop_end = 0;
    }
}

/* The stream's metadata: STREAMINFO, and the tags */
static int ReadMetadata(FLAC_PS3Music *music, Sint64 base)
{
    Uint8 header[4];
    Sint64 pos = base + 4;
    SDL_bool last = SDL_FALSE, have_info = SDL_FALSE;

    if (SDL_RWseek(music->src, base, RW_SEEK_SET) != base ||
        SDL_RWread(music->src, header, 4, 1) != 1 || SDL_memcmp(header, "fLaC", 4) != 0) {
        return Mix_SetError("music_ps3flac: not a FLAC stream");
    }
    while (!last) {
        Uint32 type, size;

        if (SDL_RWseek(music->src, pos, RW_SEEK_SET) != pos || SDL_RWread(music->src, header, 4, 1) != 1) {
            return Mix_SetError("music_ps3flac: the metadata is cut short");
        }
        last = (header[0] & 0x80) ? SDL_TRUE : SDL_FALSE;
        type = header[0] & 0x7F;
        size = ((Uint32)header[1] << 16) | ((Uint32)header[2] << 8) | header[3];
        pos += 4;

        if (type == 0 && size >= 34) {
            Uint8 si[34];
            if (SDL_RWread(music->src, si, 34, 1) != 1) {
                return Mix_SetError("music_ps3flac: the metadata is cut short");
            }
            music->min_blocksize = (si[0] << 8) | si[1];
            music->max_blocksize = (si[2] << 8) | si[3];
            music->min_framesize = (si[4] << 16) | (si[5] << 8) | si[6];
            music->rate = (si[10] << 12) | (si[11] << 4) | (si[12] >> 4);
            music->channels = ((si[12] >> 1) & 7) + 1;
            music->bps = (((si[12] & 1) << 4) | (si[13] >> 4)) + 1;
            music->total = ((Sint64)(si[13] & 15) << 32) | ((Sint64)si[14] << 24) |
                           ((Sint64)si[15] << 16) | ((Sint64)si[16] << 8) | si[17];
            have_info = SDL_TRUE;
        } else if (type == 4 && have_info && size <= 16 * 1024 * 1024) {
            Uint8 *comments = (Uint8 *)SDL_malloc(size ? size : 1);
            if (comments) {
                if (SDL_RWread(music->src, comments, size, 1) == 1) {
                    ReadComments(music, comments, size);
                }
                SDL_free(comments);
            }
        }
        pos += size;
    }
    if (!have_info) {
        return Mix_SetError("music_ps3flac: no STREAMINFO");
    }
    music->first_frame = pos;
    return 0;
}

static int AllocateDecoder(FLAC_PS3Music *music)
{
    const int out_size = (music->max_blocksize * music->channels * (int)sizeof(Sint16) + 15) & ~15;
    int i;

    music->control = (PS3Flac_Control *)memalign(128, sizeof(PS3Flac_Control));
    music->done = (PS3Flac_Done *)memalign(128, sizeof(PS3Flac_Done));
    music->ring = (PS3Flac_Desc *)memalign(128, PS3FLAC_RING * sizeof(PS3Flac_Desc));
    if (!music->control || !music->done || !music->ring) {
        return SDL_OutOfMemory();
    }
    for (i = 0; i < PS3FLAC_RING; ++i) {
        music->frames[i] = (Uint8 *)memalign(128, (size_t)music->max_bytes + 16);
        music->out[i] = (Sint16 *)memalign(128, (size_t)out_size);
        if (!music->frames[i] || !music->out[i]) {
            return SDL_OutOfMemory();
        }
    }
    SDL_zerop(music->control);
    SDL_zerop(music->done);
    SDL_memset(music->ring, 0, PS3FLAC_RING * sizeof(PS3Flac_Desc));
    music->control->ring = (uint64_t)(uintptr_t)music->ring;
    music->control->max_bytes = (uint32_t)music->max_bytes;
    music->control->max_blocksize = (uint32_t)music->max_blocksize;
    music->control->channels = (uint32_t)music->channels;

    /* Enough for two whole frames, so that the next one's header is seen */
    music->buffer_size = 2 * music->max_bytes + 64 * 1024;
    music->buffer = (Uint8 *)SDL_malloc((size_t)music->buffer_size);
    if (!music->buffer) {
        return SDL_OutOfMemory();
    }
    return 0;
}

static void *FLAC_PS3_CreateFromRW(SDL_RWops *src, int freesrc)
{
    FLAC_PS3Music *music;
    FrameHeader h;
    Sint64 base, size;

    if (!SDL_GetHintBoolean(SDL_MIXER_HINT_PS3_SPU_DECODING, SDL_TRUE)) {
        Mix_SetError("music_ps3flac: SPU decoding is turned off");
        return NULL;
    }
    base = SDL_RWtell(src);
    size = SDL_RWsize(src);
    if (base < 0 || size <= base) {
        Mix_SetError("music_ps3flac: the stream can't seek");
        return NULL;
    }

    music = (FLAC_PS3Music *)SDL_calloc(1, sizeof(FLAC_PS3Music));
    if (!music) {
        SDL_OutOfMemory();
        return NULL;
    }
    music->src = src;
    music->volume = MIX_MAX_VOLUME;
    music->file_end = size;
    meta_tags_init(&music->tags);

    if (ReadMetadata(music, base) < 0) {
        FLAC_PS3_Delete(music);
        return NULL;
    }
    if (music->channels == 3 || music->bps < 4 || music->bps > PS3FLAC_MAX_BPS ||
        music->max_blocksize < 16 || music->min_blocksize > music->max_blocksize || music->rate == 0) {
        Mix_SetError("music_ps3flac: the SPU decoder doesn't take this stream");
        FLAC_PS3_Delete(music);
        return NULL;
    }
    /* The most a frame can take, stored without compression */
    music->max_bytes = FLAC_MAX_HEADER + 2 +
                       music->channels * (8 + (music->max_blocksize * (music->bps + 1) + 7) / 8);

    if (AllocateDecoder(music) < 0) {
        FLAC_PS3_Delete(music);
        return NULL;
    }

    /* The first frame says how frames are numbered */
    if (Ensure(music, music->first_frame, 6) < 6) {
        Mix_SetError("music_ps3flac: no audio");
        FLAC_PS3_Delete(music);
        return NULL;
    }
    music->variable = (music->buffer[1] & 1) ? SDL_TRUE : SDL_FALSE;
    if (FindFrame(music, music->first_frame, music->first_frame + 1, -1, &h) < 0) {
        Mix_SetError("music_ps3flac: no audio");
        FLAC_PS3_Delete(music);
        return NULL;
    }
    if (music->total == 0) {
        /* Not known: the end of the last frame */
        Sint64 o = FindFrame(music, SDL_max(music->first_frame, music->file_end - 2 * music->max_bytes), -1, -1, &h);
        while (o >= 0) {
            music->total = SDL_max(music->total, h.pos + h.blocksize);
            o = FindFrame(music, o + 1, -1, -1, &h);
        }
    }
    if ((music->loop_end > 0) && (music->loop_end <= music->total) &&
        (music->loop_start < music->loop_end)) {
        music->loop = 1;
    }

    if (UseModule() < 0) {
        FLAC_PS3_Delete(music);
        return NULL;
    }
    music->uses_module = SDL_TRUE;
    music->spurs = SDL_PS3AcquireSPURS();
    if (!music->spurs || StartTask(music) < 0) {
        FLAC_PS3_Delete(music);
        return NULL;
    }

    music->stream = SDL_NewAudioStream(AUDIO_S16SYS, (Uint8)music->channels, music->rate,
                                       music_spec.format, music_spec.channels, music_spec.freq);
    if (!music->stream || SeekSample(music, 0, SDL_TRUE) < 0) {
        FLAC_PS3_Delete(music);
        return NULL;
    }
    music->freesrc = freesrc;
    return music;
}

static void FLAC_PS3_SetVolume(void *context, int volume)
{
    FLAC_PS3Music *music = (FLAC_PS3Music *)context;
    music->volume = volume;
}

static int FLAC_PS3_GetVolume(void *context)
{
    FLAC_PS3Music *music = (FLAC_PS3Music *)context;
    return music->volume;
}

static int FLAC_PS3_Play(void *context, int play_count)
{
    FLAC_PS3Music *music = (FLAC_PS3Music *)context;
    music->play_count = play_count;
    return SeekSample(music, 0, SDL_TRUE);
}

static void FLAC_PS3_Stop(void *context)
{
    FLAC_PS3Music *music = (FLAC_PS3Music *)context;
    SDL_AudioStreamClear(music->stream);
}

static int FLAC_PS3_GetSome(void *context, void *data, int bytes, SDL_bool *done)
{
    FLAC_PS3Music *music = (FLAC_PS3Music *)context;
    int filled;

    filled = SDL_AudioStreamGet(music->stream, data, bytes);
    if (filled != 0) {
        return filled;
    }
    if (!music->play_count) {
        /* All done */
        *done = SDL_TRUE;
        return 0;
    }

    /* Frames before a seek's target give nothing, and SDL_mixer stops
       music that gives nothing too many times, so they're skipped here */
    while (music->position < music->total) {
        if (SendFrames(music) < 0) {
            return -1;
        }
        if (music->taken == music->control->submitted) {
            break;
        }
        if (TakeFrame(music) < 0) {
            return -1;
        }
        if (SDL_AudioStreamAvailable(music->stream) > 0) {
            /* Keep the decoder busy while this is played */
            return SendFrames(music);
        }
    }

    /* The end of the stream */
    if (music->play_count == 1) {
        music->play_count = 0;
        SDL_AudioStreamFlush(music->stream);
    } else {
        int play_count = -1;
        if (music->play_count > 0) {
            play_count = (music->play_count - 1);
        }
        if (FLAC_PS3_Play(music, play_count) < 0) {
            return -1;
        }
    }
    return 0;
}

static int FLAC_PS3_GetAudio(void *context, void *data, int bytes)
{
    FLAC_PS3Music *music = (FLAC_PS3Music *)context;
    return music_pcm_getaudio(context, data, bytes, music->volume, FLAC_PS3_GetSome);
}

static int FLAC_PS3_Seek(void *context, double position)
{
    FLAC_PS3Music *music = (FLAC_PS3Music *)context;
    return SeekSample(music, (Sint64)(position * music->rate), SDL_TRUE);
}

static double FLAC_PS3_Tell(void *context)
{
    FLAC_PS3Music *music = (FLAC_PS3Music *)context;
    return (double)music->position / music->rate;
}

static double FLAC_PS3_Duration(void *context)
{
    FLAC_PS3Music *music = (FLAC_PS3Music *)context;
    return (double)music->total / music->rate;
}

static double FLAC_PS3_LoopStart(void *context)
{
    FLAC_PS3Music *music = (FLAC_PS3Music *)context;
    if (music->loop > 0) {
        return (double)music->loop_start / music->rate;
    }
    return -1.0;
}

static double FLAC_PS3_LoopEnd(void *context)
{
    FLAC_PS3Music *music = (FLAC_PS3Music *)context;
    if (music->loop > 0) {
        return (double)music->loop_end / music->rate;
    }
    return -1.0;
}

static double FLAC_PS3_LoopLength(void *context)
{
    FLAC_PS3Music *music = (FLAC_PS3Music *)context;
    if (music->loop > 0) {
        return (double)music->loop_len / music->rate;
    }
    return -1.0;
}

static const char *FLAC_PS3_GetMetaTag(void *context, Mix_MusicMetaTag tag_type)
{
    FLAC_PS3Music *music = (FLAC_PS3Music *)context;
    return meta_tags_get(&music->tags, tag_type);
}

Mix_MusicInterface Mix_MusicInterface_PS3FLAC =
{
    "PS3FLAC",
    MIX_MUSIC_PS3FLAC,
    MUS_FLAC,
    SDL_FALSE,
    SDL_FALSE,

    NULL,   /* Load */
    NULL,   /* Open */
    FLAC_PS3_CreateFromRW,
    NULL,   /* CreateFromFile */
    FLAC_PS3_SetVolume,
    FLAC_PS3_GetVolume,
    FLAC_PS3_Play,
    NULL,   /* IsPlaying */
    FLAC_PS3_GetAudio,
    NULL,   /* Jump */
    FLAC_PS3_Seek,
    FLAC_PS3_Tell,
    FLAC_PS3_Duration,
    FLAC_PS3_LoopStart,
    FLAC_PS3_LoopEnd,
    FLAC_PS3_LoopLength,
    FLAC_PS3_GetMetaTag,
    NULL,   /* GetNumTracks */
    NULL,   /* StartTrack */
    NULL,   /* Pause */
    NULL,   /* Resume */
    FLAC_PS3_Stop,
    FLAC_PS3_Delete,
    NULL,   /* Close */
    FLAC_PS3_Unload  /* Unload: Mix_Quit() */
};

#endif /* MUSIC_FLAC_PS3FLAC */

/* vi: set ts=4 sw=4 expandtab: */
