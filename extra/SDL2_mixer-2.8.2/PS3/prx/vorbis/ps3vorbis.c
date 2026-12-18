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

/* The PPU side of the SPU Vorbis decoder (see ps3vorbis.h).

   libvorbis reads the headers here and sets up its decoder, whose
   codebooks, floor and residue setup, MDCT tables and windows are then
   copied into one block of memory (PS3Vorbis_Image) for the SPU program
   (spu/ps3vorbis.spu.c). Each stream gets its own SPURS task (all of them
   in one taskset), which decodes the packets it's given in the background,
   a few ahead of the audio being taken, and goes back to waiting when there
   are none. */

#include <stdlib.h>
#include <string.h>
#include <sys/timer.h>
#include <cell/spurs.h>
#include <ppu_intrinsics.h>

#include <ogg/ogg.h>
#include <vorbis/codec.h>
#include "codec_internal.h"
#include "codebook.h"
#include "backends.h"
#include "mdct.h"

#include "ps3vorbis.h"
#include "ps3vorbis_shared.h"
#include "ps3vorbis_spu_compiled.h"

#define PS3VORBIS_PRIORITY   2    /* SPURS priority, after SDL's own audio work, as SDL_mixer's MP3 decoder */
#define PS3VORBIS_CONTENTION 2    /* streams decoded at once at most */
#define PS3VORBIS_TIMEOUT_US 2000000
#define PS3VORBIS_POLL_US    100
#define PS3VORBIS_LS_SIZE    0x40000
#define PS3VORBIS_MAX_PARTVALS 4096 /* residue classifications; more would take much of the local store */

struct PS3Vorbis_Decoder
{
    vorbis_info vi;
    vorbis_comment vc;
    long blocksizes[2];

    uint8_t *image;
    uint32_t image_size;
    PS3Vorbis_Control *control;
    PS3Vorbis_Done *done;
    PS3Vorbis_Desc *ring;
    uint8_t *state;
    uint32_t state_size;
    uint8_t *packets[PS3VORBIS_RING];
    uint32_t packet_room[PS3VORBIS_RING];
    short *out[PS3VORBIS_RING];
    int frames[PS3VORBIS_RING];

    CellSpursTaskset2 *taskset; /* shared by all the streams */
    CellSpursTaskId task;
    void *context;
    int task_started;

    uint32_t taken;       /* packets whose audio was taken */
    int have_prev;        /* as the SPU's PS3Vorbis_State, to count the frames */
    int prev_long;
    int reset_next;
};

extern const float *vorbis_window(vorbis_dsp_state *v, int W);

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
            attr.name = "SDL_mixer Vorbis";
            memset(attr.priority, PS3VORBIS_PRIORITY, sizeof(attr.priority));
            attr.maxContention = PS3VORBIS_CONTENTION;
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

static uint32_t Align16(uint32_t n)
{
    return (n + 15) & ~15U;
}

static uint32_t ILog(uint32_t v)
{
    uint32_t ret = 0;
    while (v) {
        ++ret;
        v >>= 1;
    }
    return ret;
}

/* The image, put together in two passes: the first only counts */
typedef struct
{
    uint8_t *base;
    uint32_t size;
} ImageBuilder;

static uint32_t Reserve(ImageBuilder *b, uint32_t bytes)
{
    const uint32_t offset = b->size;
    b->size += Align16(bytes);
    return offset;
}

static uint32_t AddArray(ImageBuilder *b, const void *data, uint32_t bytes)
{
    const uint32_t offset = Reserve(b, bytes);
    if (b->base && data) {
        memcpy(b->base + offset, data, bytes);
    }
    return offset;
}

/* Bytes libvorbis's floor and residue code allocates for a packet at most
   (with the SPU's 4 byte pointers) */
static uint32_t ArenaSize(const vorbis_info *vi, const codec_setup_info *ci)
{
    uint32_t floor_bytes = 0, max_map = 0;
    int i, j, k;

    for (i = 0; i < ci->floors; ++i) {
        const vorbis_info_floor1 *f = (const vorbis_info_floor1 *)ci->floor_param[i];
        uint32_t posts = 2;
        for (j = 0; j < f->partitions; ++j) {
            posts += (uint32_t)f->class_dim[f->partitionclass[j]];
        }
        if (Align16(posts * 4) > floor_bytes) {
            floor_bytes = Align16(posts * 4);
        }
    }
    for (i = 0; i < ci->maps; ++i) {
        const vorbis_info_mapping0 *m = (const vorbis_info_mapping0 *)ci->map_param[i];
        uint32_t bytes = 0;

        for (j = 0; j < m->submaps; ++j) {
            const int r = m->residuesubmap[j];
            const vorbis_info_residue0 *info = (const vorbis_info_residue0 *)ci->residue_param[r];
            const uint32_t dim = (uint32_t)ci->fullbooks[info->groupbook].dim;
            uint32_t chans = 0, max, end, partvals, partwords;

            for (k = 0; k < vi->channels; ++k) {
                if (m->chmuxlist[k] == j) {
                    ++chans;
                }
            }
            max = (uint32_t)ci->blocksizes[1] / 2 * (ci->residue_type[r] == 2 ? chans : 1);
            end = (uint32_t)info->end < max ? (uint32_t)info->end : max;
            if (end <= (uint32_t)info->begin || info->grouping <= 0 || dim == 0) {
                continue;
            }
            partvals = (end - (uint32_t)info->begin) / (uint32_t)info->grouping;
            partwords = (partvals + dim - 1) / dim;
            bytes += (ci->residue_type[r] == 2 ? 1 : chans) * Align16(partwords * 4);
        }
        if (bytes > max_map) {
            max_map = bytes;
        }
    }
    return (uint32_t)vi->channels * floor_bytes + max_map;
}

/* Fills b->base (or only counts, if it's NULL) from libvorbis's decoder
   setup in vd */
static int BuildImage(ImageBuilder *b, vorbis_dsp_state *vd)
{
    vorbis_info *vi = vd->vi;
    codec_setup_info *ci = (codec_setup_info *)vi->codec_setup;
    private_state *ps = (private_state *)vd->backend_state;
    PS3Vorbis_Image *img;
    uint32_t mode, map, floor, residue, book, i;
    int j, k;

    b->size = 0;
    Reserve(b, sizeof(PS3Vorbis_Image));
    mode = Reserve(b, (uint32_t)ci->modes * sizeof(PS3Vorbis_Mode));
    map = Reserve(b, (uint32_t)ci->maps * sizeof(PS3Vorbis_Mapping));
    floor = Reserve(b, (uint32_t)ci->floors * sizeof(PS3Vorbis_Floor));
    residue = Reserve(b, (uint32_t)ci->residues * sizeof(PS3Vorbis_Residue));
    book = Reserve(b, (uint32_t)ci->books * sizeof(PS3Vorbis_Book));
    img = b->base ? (PS3Vorbis_Image *)b->base : NULL;

    if (img) {
        img->magic = PS3VORBIS_MAGIC;
        img->channels = (uint32_t)vi->channels;
        img->blocksizes[0] = (uint32_t)ci->blocksizes[0];
        img->blocksizes[1] = (uint32_t)ci->blocksizes[1];
        img->modebits = (uint32_t)ps->modebits;
        img->modes = (uint32_t)ci->modes;
        img->maps = (uint32_t)ci->maps;
        img->floors = (uint32_t)ci->floors;
        img->residues = (uint32_t)ci->residues;
        img->books = (uint32_t)ci->books;
        img->arena = ArenaSize(vi, ci);
        img->mode = mode;
        img->map = map;
        img->floor = floor;
        img->residue = residue;
        img->book = book;
    }

    for (i = 0; i < (uint32_t)ci->modes; ++i) {
        if (img) {
            PS3Vorbis_Mode *m = (PS3Vorbis_Mode *)(b->base + mode) + i;
            m->blockflag = (uint32_t)ci->mode_param[i]->blockflag;
            m->mapping = (uint32_t)ci->mode_param[i]->mapping;
        }
    }

    for (i = 0; i < (uint32_t)ci->maps; ++i) {
        const vorbis_info_mapping0 *src = (const vorbis_info_mapping0 *)ci->map_param[i];
        if (ci->map_type[i] != 0) {
            return PS3VORBIS_ERROR_UNSUPPORTED;
        }
        if (img) {
            PS3Vorbis_Mapping *m = (PS3Vorbis_Mapping *)(b->base + map) + i;
            m->submaps = src->submaps;
            for (j = 0; j < vi->channels; ++j) {
                m->chmuxlist[j] = src->chmuxlist[j];
            }
            for (j = 0; j < 16; ++j) {
                m->floorsubmap[j] = src->floorsubmap[j];
                m->residuesubmap[j] = src->residuesubmap[j];
            }
            m->coupling_steps = src->coupling_steps;
            for (j = 0; j < 256; ++j) {
                m->coupling_mag[j] = src->coupling_mag[j];
                m->coupling_ang[j] = src->coupling_ang[j];
            }
        }
    }

    for (i = 0; i < (uint32_t)ci->floors; ++i) {
        const vorbis_look_floor1 *look = (const vorbis_look_floor1 *)ps->flr[i];
        const vorbis_info_floor1 *info;

        if (ci->floor_type[i] != 1) {
            return PS3VORBIS_ERROR_UNSUPPORTED; /* floor 0, which no encoder since 2001 uses */
        }
        info = look->vi;
        if (img) {
            PS3Vorbis_Floor *f = (PS3Vorbis_Floor *)(b->base + floor) + i;
            f->partitions = info->partitions;
            for (j = 0; j < 31; ++j) {
                f->partitionclass[j] = info->partitionclass[j];
            }
            for (j = 0; j < 16; ++j) {
                f->class_dim[j] = info->class_dim[j];
                f->class_subs[j] = info->class_subs[j];
                f->class_book[j] = info->class_book[j];
                for (k = 0; k < 8; ++k) {
                    f->class_subbook[j][k] = info->class_subbook[j][k];
                }
            }
            f->mult = info->mult;
            for (j = 0; j < 65; ++j) {
                f->postlist[j] = info->postlist[j];
                f->forward_index[j] = look->forward_index[j];
            }
            for (j = 0; j < 63; ++j) {
                f->loneighbor[j] = look->loneighbor[j];
                f->hineighbor[j] = look->hineighbor[j];
            }
            f->posts = look->posts;
            f->n = look->n;
            f->quant_q = look->quant_q;
        }
    }

    for (i = 0; i < (uint32_t)ci->residues; ++i) {
        const vorbis_info_residue0 *info = (const vorbis_info_residue0 *)ci->residue_param[i];
        const codebook *phrasebook = &ci->fullbooks[info->groupbook];
        const int dim = (int)phrasebook->dim;
        int stages = 0, acc = 0, partvals = 1;
        uint32_t decodemap;

        if (ci->residue_type[i] > 2 || dim <= 0) {
            return PS3VORBIS_ERROR_UNSUPPORTED;
        }
        for (j = 0; j < dim; ++j) {
            partvals *= info->partitions;
            if (partvals > PS3VORBIS_MAX_PARTVALS) {
                return PS3VORBIS_ERROR_UNSUPPORTED;
            }
        }
        decodemap = Reserve(b, (uint32_t)(partvals * dim) * sizeof(int32_t));
        if (img) {
            PS3Vorbis_Residue *r = (PS3Vorbis_Residue *)(b->base + residue) + i;
            int32_t *dm = (int32_t *)(b->base + decodemap);

            r->type = ci->residue_type[i];
            r->begin = (int32_t)info->begin;
            r->end = (int32_t)info->end;
            r->grouping = info->grouping;
            r->partitions = info->partitions;
            r->partvals = info->partvals;
            r->groupbook = info->groupbook;
            for (j = 0; j < 64; ++j) {
                r->secondstages[j] = info->secondstages[j];
                for (k = 0; k < 8; ++k) {
                    r->partbooks[j][k] = -1;
                }
            }
            /* As res0_look() */
            for (j = 0; j < info->partitions; ++j) {
                const int s = (int)ILog((uint32_t)info->secondstages[j]);
                if (s > stages) {
                    stages = s;
                }
                for (k = 0; k < s; ++k) {
                    if (info->secondstages[j] & (1 << k)) {
                        r->partbooks[j][k] = info->booklist[acc++];
                    }
                }
            }
            r->stages = stages;
            r->look_partvals = partvals;
            r->decodemap = decodemap;
            for (j = 0; j < partvals; ++j) {
                long val = j;
                long mult = partvals / info->partitions;
                for (k = 0; k < dim; ++k) {
                    const long deco = val / mult;
                    val -= deco * mult;
                    mult /= info->partitions;
                    dm[j * dim + k] = (int32_t)deco;
                }
            }
        }
    }

    for (i = 0; i < (uint32_t)ci->books; ++i) {
        const codebook *c = &ci->fullbooks[i];
        const uint32_t used = (uint32_t)c->used_entries;
        PS3Vorbis_Book rec;

        memset(&rec, 0, sizeof(rec));
        rec.dim = (uint32_t)c->dim;
        rec.entries = (uint32_t)c->entries;
        rec.used_entries = used;
        rec.dec_firsttablen = (uint32_t)c->dec_firsttablen;
        rec.dec_maxlength = (uint32_t)c->dec_maxlength;
        if (used) {
            if (c->valuelist) {
                rec.valuelist = AddArray(b, c->valuelist, (uint32_t)c->dim * used * sizeof(float));
            }
            if (c->codelist) {
                rec.codelist = AddArray(b, c->codelist, used * sizeof(ogg_uint32_t));
            }
            if (c->dec_index) {
                rec.dec_index = AddArray(b, c->dec_index, used * sizeof(int));
            }
            if (c->dec_codelengths) {
                rec.dec_codelengths = AddArray(b, c->dec_codelengths, used);
            }
            if (c->dec_firsttable) {
                rec.dec_firsttable = AddArray(b, c->dec_firsttable, (1U << c->dec_firsttablen) * sizeof(ogg_uint32_t));
            }
        }
        if (img) {
            memcpy((PS3Vorbis_Book *)(b->base + book) + i, &rec, sizeof(rec));
        }
    }

    for (i = 0; i < 2; ++i) {
        const mdct_lookup *m = (const mdct_lookup *)ps->transform[i][0];
        const uint32_t trig = AddArray(b, m->trig, (uint32_t)(m->n + m->n / 4) * sizeof(float));
        const uint32_t bitrev = AddArray(b, m->bitrev, (uint32_t)(m->n / 4) * sizeof(int));
        const uint32_t window = AddArray(b, vorbis_window(vd, (int)i), (uint32_t)ci->blocksizes[i] / 2 * sizeof(float));

        if (img) {
            img->mdct[i].n = m->n;
            img->mdct[i].log2n = m->log2n;
            img->mdct[i].scale = m->scale;
            img->mdct[i].trig = trig;
            img->mdct[i].bitrev = bitrev;
            img->window[i] = window;
        }
    }

    if (img) {
        img->size = b->size;
    }
    return 0;
}

/* Which parts of the local store a task's context save keeps: its
   writable data and its stack, as SDL's own tasks (SDL_ps3spurs.c) */
static int GetSaveLsPattern(const uint8_t *elf, CellSpursTaskLsPattern *pattern)
{
    CellSpursTaskLsPattern part;
    uint32_t phoff;
    uint16_t phentsize, phnum, i;

    memcpy(&phoff, elf + 28, 4);
    memcpy(&phentsize, elf + 42, 2);
    memcpy(&phnum, elf + 44, 2);
    if (cellSpursTaskGenerateLsPattern(pattern, PS3VORBIS_LS_SIZE - PS3VORBIS_STACK, PS3VORBIS_STACK) != CELL_OK) {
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

static void StopTask(PS3Vorbis_Decoder *d)
{
    if (d->task_started) {
        int exit_code, waited = 0;

        d->control->quit = 1;
        __sync();
        cellSpursSendSignal((CellSpursTaskset *)d->taskset, d->task);
        while (cellSpursTryJoinTask2(d->taskset, d->task, &exit_code) != CELL_OK) {
            if (waited >= PS3VORBIS_TIMEOUT_US) {
                /* It never ran: leave everything it uses (and the taskset)
                   rather than wait forever */
                d->taskset = NULL;
                d->context = NULL;
                d->control = NULL;
                d->done = NULL;
                d->ring = NULL;
                d->state = NULL;
                d->image = NULL;
                memset(d->packets, 0, sizeof(d->packets));
                memset(d->out, 0, sizeof(d->out));
                break;
            }
            sys_timer_usleep(PS3VORBIS_POLL_US);
            waited += PS3VORBIS_POLL_US;
        }
        d->task_started = 0;
    }
    if (d->taskset) {
        DoneWithTaskset();
        d->taskset = NULL;
    }
}

void PS3Vorbis_Close(PS3Vorbis_Decoder *d)
{
    int i;

    if (!d) {
        return;
    }
    StopTask(d);
    free(d->context);
    free(d->image);
    free(d->control);
    free(d->done);
    free(d->ring);
    free(d->state);
    for (i = 0; i < PS3VORBIS_RING; ++i) {
        free(d->packets[i]);
        free(d->out[i]);
    }
    vorbis_comment_clear(&d->vc);
    vorbis_info_clear(&d->vi);
    free(d);
}

static int StartTask(PS3Vorbis_Decoder *d, CellSpurs *spurs)
{
    CellSpursTaskAttribute2 task_attr;
    CellSpursTaskArgument args;
    uint32_t context_size;
    int waited = 0;

    d->taskset = UseTaskset(spurs);
    if (!d->taskset) {
        return PS3VORBIS_ERROR_SPU;
    }

    cellSpursTaskAttribute2Initialize(&task_attr);
    if (!GetSaveLsPattern(PS3Vorbis_SPUProgram, &task_attr.lsPattern) ||
        cellSpursTaskGetContextSaveAreaSize(&context_size, &task_attr.lsPattern) != CELL_OK) {
        return PS3VORBIS_ERROR_SPU;
    }
    d->context = memalign(CELL_SPURS_TASK_CONTEXT_ALIGN, context_size);
    if (!d->context) {
        return PS3VORBIS_ERROR_MEMORY;
    }
    task_attr.sizeContext = context_size;
    task_attr.eaContext = (uint64_t)(uintptr_t)d->context;
    task_attr.name = "SDL_mixer Vorbis";
    memset(&args, 0, sizeof(args));
    args.u64[0] = (uint64_t)(uintptr_t)d->control;
    args.u64[1] = (uint64_t)(uintptr_t)d->done;
    if (cellSpursCreateTask2(d->taskset, &d->task, PS3Vorbis_SPUProgram, &args, &task_attr) != CELL_OK) {
        return PS3VORBIS_ERROR_SPU;
    }
    d->task_started = 1;

    /* It loads the image and says whether the stream fits */
    __sync();
    if (cellSpursSendSignal((CellSpursTaskset *)d->taskset, d->task) != CELL_OK) {
        return PS3VORBIS_ERROR_SPU;
    }
    while (((volatile PS3Vorbis_Done *)d->done)->status == PS3VORBIS_STATUS_STARTING) {
        if (waited >= PS3VORBIS_TIMEOUT_US) {
            return PS3VORBIS_ERROR_SPU;
        }
        sys_timer_usleep(PS3VORBIS_POLL_US);
        waited += PS3VORBIS_POLL_US;
    }
    __lwsync();
    if (d->done->status != PS3VORBIS_STATUS_READY) {
        return PS3VORBIS_ERROR_UNSUPPORTED;
    }
    return 0;
}

PS3Vorbis_Decoder *PS3Vorbis_Open(struct CellSpurs *spurs, ogg_packet *headers[3], int *error)
{
    PS3Vorbis_Decoder *d;
    vorbis_dsp_state vd;
    ImageBuilder builder;
    codec_setup_info *ci;
    uint32_t out_size;
    int i, result;

    d = (PS3Vorbis_Decoder *)calloc(1, sizeof(*d));
    if (!d) {
        *error = PS3VORBIS_ERROR_MEMORY;
        return NULL;
    }
    vorbis_info_init(&d->vi);
    vorbis_comment_init(&d->vc);
    for (i = 0; i < 3; ++i) {
        if (vorbis_synthesis_headerin(&d->vi, &d->vc, headers[i]) != 0) {
            PS3Vorbis_Close(d);
            *error = PS3VORBIS_ERROR_HEADER;
            return NULL;
        }
    }
    ci = (codec_setup_info *)d->vi.codec_setup;
    if (d->vi.channels < 1 || d->vi.channels > PS3VORBIS_MAX_CHANNELS || ci->blocksizes[1] > 8192) {
        PS3Vorbis_Close(d);
        *error = PS3VORBIS_ERROR_UNSUPPORTED;
        return NULL;
    }
    d->blocksizes[0] = ci->blocksizes[0];
    d->blocksizes[1] = ci->blocksizes[1];

    /* libvorbis's decoder setup, copied into the image */
    if (vorbis_synthesis_init(&vd, &d->vi) != 0) {
        PS3Vorbis_Close(d);
        *error = PS3VORBIS_ERROR_HEADER;
        return NULL;
    }
    builder.base = NULL;
    result = BuildImage(&builder, &vd);
    if (result == 0) {
        d->image_size = builder.size;
        d->image = (uint8_t *)memalign(128, d->image_size);
        if (d->image) {
            memset(d->image, 0, d->image_size);
            builder.base = d->image;
            result = BuildImage(&builder, &vd);
        } else {
            result = PS3VORBIS_ERROR_MEMORY;
        }
    }
    vorbis_dsp_clear(&vd);
    if (result < 0) {
        PS3Vorbis_Close(d);
        *error = result;
        return NULL;
    }

    d->control = (PS3Vorbis_Control *)memalign(128, sizeof(PS3Vorbis_Control));
    d->done = (PS3Vorbis_Done *)memalign(128, sizeof(PS3Vorbis_Done));
    d->ring = (PS3Vorbis_Desc *)memalign(128, PS3VORBIS_RING * sizeof(PS3Vorbis_Desc));
    d->state_size = Align16(sizeof(PS3Vorbis_State) + (uint32_t)d->vi.channels * (uint32_t)(d->blocksizes[1] / 2) * sizeof(float));
    d->state = (uint8_t *)memalign(128, d->state_size);
    out_size = Align16((uint32_t)(d->blocksizes[1] / 2) * (uint32_t)d->vi.channels * sizeof(short));
    for (i = 0; i < PS3VORBIS_RING; ++i) {
        d->out[i] = (short *)memalign(128, out_size);
        if (!d->out[i]) {
            break;
        }
    }
    if (!d->control || !d->done || !d->ring || !d->state || i < PS3VORBIS_RING) {
        PS3Vorbis_Close(d);
        *error = PS3VORBIS_ERROR_MEMORY;
        return NULL;
    }
    memset(d->control, 0, sizeof(*d->control));
    memset(d->done, 0, sizeof(*d->done));
    memset(d->ring, 0, PS3VORBIS_RING * sizeof(PS3Vorbis_Desc));
    memset(d->state, 0, d->state_size);
    d->control->image = (uint64_t)(uintptr_t)d->image;
    d->control->image_size = d->image_size;
    d->control->state = (uint64_t)(uintptr_t)d->state;
    d->control->ring = (uint64_t)(uintptr_t)d->ring;
    d->reset_next = 1;

    result = StartTask(d, spurs);
    if (result < 0) {
        PS3Vorbis_Close(d);
        *error = result;
        return NULL;
    }
    *error = 0;
    return d;
}

vorbis_info *PS3Vorbis_Info(PS3Vorbis_Decoder *d)
{
    return &d->vi;
}

vorbis_comment *PS3Vorbis_Comment(PS3Vorbis_Decoder *d)
{
    return &d->vc;
}

long PS3Vorbis_PacketBlocksize(PS3Vorbis_Decoder *d, ogg_packet *op)
{
    return vorbis_packet_blocksize(&d->vi, op);
}

int PS3Vorbis_Queued(PS3Vorbis_Decoder *d)
{
    return (int)(d->control->submitted - d->taken);
}

int PS3Vorbis_Decode(PS3Vorbis_Decoder *d, ogg_packet *op)
{
    const uint32_t n = d->control->submitted;
    const int slot = (int)(n % PS3VORBIS_RING);
    const long size = vorbis_packet_blocksize(&d->vi, op);
    PS3Vorbis_Desc *desc = &d->ring[slot];
    int is_long;

    if (size <= 0) {
        return PS3VORBIS_SKIPPED; /* as libvorbis, which doesn't take it */
    }
    if (n - d->taken >= PS3VORBIS_RING) {
        return PS3VORBIS_FULL;
    }
    is_long = (size == d->blocksizes[1]);

    memset(desc, 0, sizeof(*desc));
    if (op->bytes > PS3VORBIS_MAX_PACKET) {
        desc->flags = PS3VORBIS_DESC_SILENCE | (is_long ? PS3VORBIS_DESC_LONG : 0);
    } else {
        if (d->packet_room[slot] < (uint32_t)op->bytes) {
            const uint32_t room = Align16((uint32_t)op->bytes) + 256;
            uint8_t *p = (uint8_t *)memalign(16, room);
            if (!p) {
                return PS3VORBIS_ERROR_MEMORY;
            }
            free(d->packets[slot]);
            d->packets[slot] = p;
            d->packet_room[slot] = room;
        }
        memcpy(d->packets[slot], op->packet, (size_t)op->bytes);
        desc->packet = (uint64_t)(uintptr_t)d->packets[slot];
        desc->bytes = (uint32_t)op->bytes;
    }
    desc->out = (uint64_t)(uintptr_t)d->out[slot];
    if (d->reset_next) {
        desc->flags |= PS3VORBIS_DESC_RESET;
        d->have_prev = 0;
        d->reset_next = 0;
    }

    /* The audio it gives, as libvorbis counts it */
    d->frames[slot] = d->have_prev ? (int)(d->blocksizes[d->prev_long] / 4 + size / 4) : 0;
    d->have_prev = 1;
    d->prev_long = is_long;

    __lwsync(); /* the packet and its descriptor before the count */
    d->control->submitted = n + 1;
    __sync();
    if (cellSpursSendSignal((CellSpursTaskset *)d->taskset, d->task) != CELL_OK) {
        return PS3VORBIS_ERROR_SPU;
    }
    return PS3VORBIS_QUEUED;
}

/* Waits until the SPU has done count packets */
static int WaitDone(PS3Vorbis_Decoder *d, uint32_t count)
{
    int waited = 0;

    while ((int32_t)(((volatile PS3Vorbis_Done *)d->done)->done - count) < 0) {
        if (waited >= PS3VORBIS_TIMEOUT_US) {
            return PS3VORBIS_ERROR_SPU;
        }
        sys_timer_usleep(PS3VORBIS_POLL_US);
        waited += PS3VORBIS_POLL_US;
    }
    __lwsync(); /* the audio is read after the SPU wrote it */
    return 0;
}

int PS3Vorbis_GetPcm(PS3Vorbis_Decoder *d, const short **pcm)
{
    int slot, result;

    if (d->taken == d->control->submitted) {
        return PS3VORBIS_ERROR_NOTHING;
    }
    result = WaitDone(d, d->taken + 1);
    if (result < 0) {
        return result;
    }
    slot = (int)(d->taken % PS3VORBIS_RING);
    ++d->taken;
    *pcm = d->out[slot];
    return d->frames[slot];
}

int PS3Vorbis_Reset(PS3Vorbis_Decoder *d)
{
    const int result = WaitDone(d, d->control->submitted);

    d->taken = d->control->submitted;
    d->reset_next = 1;
    return result;
}

/* vi: set ts=4 sw=4 expandtab: */
