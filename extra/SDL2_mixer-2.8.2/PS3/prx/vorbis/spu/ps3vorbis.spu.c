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

/* SPURS task that decodes Vorbis audio packets for SDL_mixer on the PS3
   (see ../ps3vorbis.c), one task for each stream.

   The packet decoding is libvorbis's own: its codebook, floor 1, residue
   and MDCT code is compiled in here unchanged, working on structures built
   in the local store from the stream's setup image (PS3Vorbis_Image). The
   rest of what libvorbis's mapping 0 and vorbis_synthesis_blockin() do is
   done here the same way: channel coupling, and overlapping each block with
   the last one through the windows. The audio is given out as 16-bit
   samples, interleaved, rounded to the nearest value.

   Everything kept between packets is in main memory: the image, and the
   last block's second half (PS3Vorbis_State). They're in the task's
   volatile area while it runs, which other tasks may use while this one
   waits or gives way to them, so they're loaded again each time it
   continues. A stream that doesn't fit in the local store gets
   PS3VORBIS_STATUS_NO_ROOM and is decoded on the PPU instead. */

#include <stdint.h>
#include <string.h>
#include <spu_intrinsics.h>
#include <spu_mfcio.h>
#include <stdlib.h>
#include <cell/spurs/task.h>

/* libvorbis's decoding, and libogg's bit reader */
#include "codebook.c"
#include "floor1.c"
#include "res0.c"
#include "mdct.c"
#include "bitwise.c"

#include "../ps3vorbis_shared.h"

/* No heap, a stack of PS3VORBIS_STACK bytes (it takes only a number); the
   rest of the LS is the volatile area */
CELL_SPU_LS_PARAM(0, 16 * 1024);

#define DMA_MAX 16384

static PS3Vorbis_Control control __attribute__((aligned(128)));
static PS3Vorbis_Done done __attribute__((aligned(128)));
static PS3Vorbis_Desc desc __attribute__((aligned(16)));

/* The volatile area */
static uint8_t *area;
static uint32_t area_size;
static uint32_t area_used;

/* In the volatile area while running */
static uint8_t *image_ls;
static const PS3Vorbis_Image *image;
static const PS3Vorbis_Mode *modes;
static const PS3Vorbis_Mapping *maps;
static const PS3Vorbis_Residue *residues;
static codebook *books;
static vorbis_look_floor1 *floor_looks;
static vorbis_look_residue0 *residue_looks;
static const float *windows[2];
static mdct_lookup mdct[2];
static codec_setup_info *setup;
static vorbis_info info;
static vorbis_dsp_state dsp;
static vorbis_block block;
static float *pcm[PS3VORBIS_MAX_CHANNELS];
static PS3Vorbis_State *state;
static float *overlap[PS3VORBIS_MAX_CHANNELS];
static uint32_t state_size;
static uint8_t *packet;
static float *mixed;
static int16_t *out;
static uint8_t *arena;
static uint32_t arena_size;
static uint32_t arena_used;
static int channels;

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

static void *Alloc(uint32_t size)
{
    void *p;

    size = (size + 15) & ~15U;
    if (size > area_size - area_used) {
        return NULL;
    }
    p = area + area_used;
    area_used += size;
    return p;
}

/* What libvorbis's functions here use from outside them */

int ov_ilog(ogg_uint32_t v)
{
    int ret;
    for (ret = 0; v; ret++) {
        v >>= 1;
    }
    return ret;
}

void *_vorbis_block_alloc(vorbis_block *vb, long bytes)
{
    void *p;

    (void)vb;
    bytes = (bytes + 15) & ~15L;
    if ((uint32_t)bytes > arena_size - arena_used) {
        /* Can't happen: the image says how much a packet can need */
        return arena;
    }
    p = arena + arena_used;
    arena_used += (uint32_t)bytes;
    return p;
}

#define AT(type, offset) ((offset) ? (type)(image_ls + (offset)) : (type)0)

/* Copies the image into the volatile area and builds libvorbis's
   structures from it; then loads the state */
static int Load(void)
{
    uint32_t i, j, k, size;
    const PS3Vorbis_Book *ib;
    const PS3Vorbis_Floor *ifl;

    area_used = 0;
    if (control.image_size < sizeof(PS3Vorbis_Image) || (control.image_size & 15)) {
        return PS3VORBIS_STATUS_BAD;
    }
    image_ls = (uint8_t *)Alloc(control.image_size);
    if (!image_ls) {
        return PS3VORBIS_STATUS_NO_ROOM;
    }
    Get(image_ls, control.image, control.image_size);
    image = (const PS3Vorbis_Image *)image_ls;
    if (image->magic != PS3VORBIS_MAGIC || image->size != control.image_size ||
        image->channels < 1 || image->channels > PS3VORBIS_MAX_CHANNELS ||
        image->blocksizes[0] < 64 || image->blocksizes[1] > 8192 || image->blocksizes[0] > image->blocksizes[1]) {
        return PS3VORBIS_STATUS_BAD;
    }
    channels = (int)image->channels;
    modes = AT(const PS3Vorbis_Mode *, image->mode);
    maps = AT(const PS3Vorbis_Mapping *, image->map);
    residues = AT(const PS3Vorbis_Residue *, image->residue);
    windows[0] = AT(const float *, image->window[0]);
    windows[1] = AT(const float *, image->window[1]);

    /* The codebooks */
    books = (codebook *)Alloc(image->books * sizeof(codebook));
    if (!books) {
        return PS3VORBIS_STATUS_NO_ROOM;
    }
    ib = AT(const PS3Vorbis_Book *, image->book);
    for (i = 0; i < image->books; ++i) {
        codebook *b = &books[i];
        memset(b, 0, sizeof(*b));
        b->dim = ib[i].dim;
        b->entries = ib[i].entries;
        b->used_entries = ib[i].used_entries;
        b->valuelist = AT(float *, ib[i].valuelist);
        b->codelist = AT(ogg_uint32_t *, ib[i].codelist);
        b->dec_index = AT(int *, ib[i].dec_index);
        b->dec_codelengths = AT(char *, ib[i].dec_codelengths);
        b->dec_firsttable = AT(ogg_uint32_t *, ib[i].dec_firsttable);
        b->dec_firsttablen = (int)ib[i].dec_firsttablen;
        b->dec_maxlength = (int)ib[i].dec_maxlength;
    }

    /* The floors; libvorbis's structures have the same fields as the
       image's, plus some only used to encode */
    floor_looks = (vorbis_look_floor1 *)Alloc(image->floors * sizeof(vorbis_look_floor1));
    if (!floor_looks) {
        return PS3VORBIS_STATUS_NO_ROOM;
    }
    ifl = AT(const PS3Vorbis_Floor *, image->floor);
    for (i = 0; i < image->floors; ++i) {
        vorbis_info_floor1 *fi = (vorbis_info_floor1 *)Alloc(sizeof(vorbis_info_floor1));
        vorbis_look_floor1 *fl = &floor_looks[i];
        const PS3Vorbis_Floor *f = &ifl[i];

        if (!fi) {
            return PS3VORBIS_STATUS_NO_ROOM;
        }
        memset(fi, 0, sizeof(*fi));
        memset(fl, 0, sizeof(*fl));
        fi->partitions = f->partitions;
        for (j = 0; j < 31; ++j) {
            fi->partitionclass[j] = f->partitionclass[j];
        }
        for (j = 0; j < 16; ++j) {
            fi->class_dim[j] = f->class_dim[j];
            fi->class_subs[j] = f->class_subs[j];
            fi->class_book[j] = f->class_book[j];
            for (k = 0; k < 8; ++k) {
                fi->class_subbook[j][k] = f->class_subbook[j][k];
            }
        }
        fi->mult = f->mult;
        for (j = 0; j < 65; ++j) {
            fi->postlist[j] = f->postlist[j];
            fl->forward_index[j] = f->forward_index[j];
        }
        for (j = 0; j < 63; ++j) {
            fl->loneighbor[j] = f->loneighbor[j];
            fl->hineighbor[j] = f->hineighbor[j];
        }
        fl->posts = f->posts;
        fl->n = f->n;
        fl->quant_q = f->quant_q;
        fl->vi = fi;
    }

    /* The residues */
    residue_looks = (vorbis_look_residue0 *)Alloc(image->residues * sizeof(vorbis_look_residue0));
    if (!residue_looks) {
        return PS3VORBIS_STATUS_NO_ROOM;
    }
    for (i = 0; i < image->residues; ++i) {
        const PS3Vorbis_Residue *r = &residues[i];
        vorbis_info_residue0 *ri = (vorbis_info_residue0 *)Alloc(sizeof(vorbis_info_residue0));
        vorbis_look_residue0 *rl = &residue_looks[i];
        const int32_t *map = AT(const int32_t *, r->decodemap);
        const uint32_t dim = books[r->groupbook].dim;

        if (!ri) {
            return PS3VORBIS_STATUS_NO_ROOM;
        }
        memset(ri, 0, sizeof(*ri));
        memset(rl, 0, sizeof(*rl));
        ri->begin = r->begin;
        ri->end = r->end;
        ri->grouping = r->grouping;
        ri->partitions = r->partitions;
        ri->partvals = r->partvals;
        ri->groupbook = r->groupbook;
        for (j = 0; j < 64; ++j) {
            ri->secondstages[j] = r->secondstages[j];
        }
        rl->info = ri;
        rl->parts = r->partitions;
        rl->stages = r->stages;
        rl->fullbooks = books;
        rl->phrasebook = &books[r->groupbook];
        rl->partvals = r->look_partvals;
        rl->partbooks = (codebook ***)Alloc((uint32_t)r->partitions * sizeof(codebook **));
        rl->decodemap = (int **)Alloc((uint32_t)r->look_partvals * sizeof(int *));
        if (!rl->partbooks || !rl->decodemap) {
            return PS3VORBIS_STATUS_NO_ROOM;
        }
        for (j = 0; j < (uint32_t)r->partitions; ++j) {
            rl->partbooks[j] = NULL;
            if (r->secondstages[j]) {
                rl->partbooks[j] = (codebook **)Alloc(8 * sizeof(codebook *));
                if (!rl->partbooks[j]) {
                    return PS3VORBIS_STATUS_NO_ROOM;
                }
                for (k = 0; k < 8; ++k) {
                    rl->partbooks[j][k] = (r->partbooks[j][k] >= 0) ? &books[r->partbooks[j][k]] : NULL;
                }
            }
        }
        for (j = 0; j < (uint32_t)r->look_partvals; ++j) {
            rl->decodemap[j] = (int *)(map + j * dim);
        }
    }

    /* What the floor and residue functions look at */
    setup = (codec_setup_info *)Alloc(sizeof(codec_setup_info));
    if (!setup) {
        return PS3VORBIS_STATUS_NO_ROOM;
    }
    memset(setup, 0, sizeof(*setup));
    setup->blocksizes[0] = image->blocksizes[0];
    setup->blocksizes[1] = image->blocksizes[1];
    setup->fullbooks = books;
    memset(&info, 0, sizeof(info));
    info.channels = channels;
    info.codec_setup = setup;
    memset(&dsp, 0, sizeof(dsp));
    dsp.vi = &info;
    memset(&block, 0, sizeof(block));
    block.vd = &dsp;

    for (i = 0; i < 2; ++i) {
        mdct[i].n = image->mdct[i].n;
        mdct[i].log2n = image->mdct[i].log2n;
        mdct[i].scale = image->mdct[i].scale;
        mdct[i].trig = AT(float *, image->mdct[i].trig);
        mdct[i].bitrev = AT(int *, image->mdct[i].bitrev);
    }

    /* Room for a packet */
    for (i = 0; i < (uint32_t)channels; ++i) {
        pcm[i] = (float *)Alloc(image->blocksizes[1] * sizeof(float));
        if (!pcm[i]) {
            return PS3VORBIS_STATUS_NO_ROOM;
        }
    }
    size = (uint32_t)channels * (image->blocksizes[1] / 2) * sizeof(float);
    state_size = (uint32_t)sizeof(PS3Vorbis_State) + size;
    state = (PS3Vorbis_State *)Alloc(state_size);
    packet = (uint8_t *)Alloc(PS3VORBIS_MAX_PACKET + 32);
    mixed = (float *)Alloc(image->blocksizes[1] / 2 * sizeof(float) + 16);
    out = (int16_t *)Alloc(image->blocksizes[1] / 2 * (uint32_t)channels * sizeof(int16_t) + 16);
    arena_size = (image->arena + 15) & ~15U;
    arena = (uint8_t *)Alloc(arena_size + 16);
    done.ls_needed = area_used;
    done.ls_free = area_size;
    if (!state || !packet || !mixed || !out || !arena) {
        return PS3VORBIS_STATUS_NO_ROOM;
    }
    for (i = 0; i < (uint32_t)channels; ++i) {
        overlap[i] = (float *)(state + 1) + i * (image->blocksizes[1] / 2);
    }
    Get(state, control.state, state_size);
    return PS3VORBIS_STATUS_READY;
}

static void SaveState(void)
{
    Put(state, control.state, state_size);
}

/* Brings the packet into the local store, wherever it is in memory */
static const uint8_t *GetPacket(uint64_t ea, uint32_t bytes)
{
    const uint64_t start = ea & ~15ULL;
    const uint32_t size = (uint32_t)(((ea + bytes + 15) & ~15ULL) - start);

    Get(packet, start, size);
    return packet + (ea - start);
}

/* As SDL_Convert_F32_to_S16(): scaled by 32768, rounded to the nearest
   integer (halfway values to the even one), clamped. SPU float arithmetic
   rounds toward zero, so it's rounded from the bits. */
static vec_int4 ConvertF32ToS16(vec_float4 f)
{
    const vec_uint4 bits = (vec_uint4)f;
    const vec_uint4 m = spu_or(spu_and(bits, spu_splats(0x007FFFFFU)), spu_splats(0x00800000U));
    const vec_int4 e = (vec_int4)spu_and(spu_rlmask(bits, -23), spu_splats(0xFFU));
    vec_int4 shift = spu_sub(spu_splats(135), e);
    const vec_uint4 big = spu_cmpgt(spu_splats(1), shift);
    vec_uint4 q, rest, half, up, low, high;

    shift = spu_sel(shift, spu_splats(31), spu_cmpgt(shift, spu_splats(31)));
    shift = spu_sel(shift, spu_splats(1), big);
    q = spu_rlmask(m, spu_sub(spu_splats(0), shift));
    rest = spu_and(m, spu_sub(spu_sl(spu_splats(1U), (vec_uint4)shift), spu_splats(1U)));
    half = spu_sl(spu_splats(1U), (vec_uint4)spu_sub(shift, spu_splats(1)));
    up = spu_or(spu_cmpgt(rest, half), spu_and(spu_cmpeq(rest, half), spu_cmpeq(spu_and(q, spu_splats(1U)), spu_splats(1U))));
    q = spu_sub(q, up);
    q = spu_sel(q, spu_splats(0x8000U), big);

    low = spu_sel(q, spu_splats(0x8000U), spu_cmpgt(q, spu_splats(0x8000U)));
    high = spu_sel(q, spu_splats(0x7FFFU), spu_cmpgt(q, spu_splats(0x7FFFU)));
    return spu_sel((vec_int4)high, spu_sub(spu_splats(0), (vec_int4)low), spu_cmpgt(spu_splats(0), (vec_int4)bits));
}

/* mapping0_inverse(): the packet's audio into pcm[], as libvorbis does it.
   Returns 0 if the packet isn't audio this stream can decode. */
static int DecodeBlock(const uint8_t *data, uint32_t bytes, int *W)
{
    const PS3Vorbis_Mapping *map;
    void *floormemo[PS3VORBIS_MAX_CHANNELS];
    int nonzero[PS3VORBIS_MAX_CHANNELS];
    float *pcmbundle[PS3VORBIS_MAX_CHANNELS];
    int zerobundle[PS3VORBIS_MAX_CHANNELS];
    oggpack_buffer *opb = &block.opb;
    int mode, n, i, j;

    oggpack_readinit(opb, (unsigned char *)data, (long)bytes);
    if (oggpack_read(opb, 1) != 0) {
        return 0;
    }
    mode = (int)oggpack_read(opb, (int)image->modebits);
    if (mode < 0 || (uint32_t)mode >= image->modes) {
        return 0;
    }
    *W = (int)modes[mode].blockflag;
    if (*W) {
        oggpack_read(opb, 1); /* the windows come from the block sizes */
        if (oggpack_read(opb, 1) == -1) {
            return 0;
        }
    }
    map = &maps[modes[mode].mapping];
    n = (int)image->blocksizes[*W];
    block.W = *W;
    block.pcmend = n;
    arena_used = 0;

    /* The spectral envelope */
    for (i = 0; i < channels; ++i) {
        const int submap = map->chmuxlist[i];
        floormemo[i] = floor1_inverse1(&block, (vorbis_look_floor *)&floor_looks[map->floorsubmap[submap]]);
        nonzero[i] = floormemo[i] ? 1 : 0;
        memset(pcm[i], 0, sizeof(float) * n / 2);
    }

    /* Channel coupling can 'dirty' the nonzero listing */
    for (i = 0; i < map->coupling_steps; ++i) {
        if (nonzero[map->coupling_mag[i]] || nonzero[map->coupling_ang[i]]) {
            nonzero[map->coupling_mag[i]] = 1;
            nonzero[map->coupling_ang[i]] = 1;
        }
    }

    /* The residue */
    for (i = 0; i < map->submaps; ++i) {
        const int r = map->residuesubmap[i];
        int ch_in_bundle = 0;

        for (j = 0; j < channels; ++j) {
            if (map->chmuxlist[j] == i) {
                zerobundle[ch_in_bundle] = nonzero[j];
                pcmbundle[ch_in_bundle++] = pcm[j];
            }
        }
        switch (residues[r].type) {
        case 0:
            res0_inverse(&block, (vorbis_look_residue *)&residue_looks[r], pcmbundle, zerobundle, ch_in_bundle);
            break;
        case 1:
            res1_inverse(&block, (vorbis_look_residue *)&residue_looks[r], pcmbundle, zerobundle, ch_in_bundle);
            break;
        default:
            res2_inverse(&block, (vorbis_look_residue *)&residue_looks[r], pcmbundle, zerobundle, ch_in_bundle);
            break;
        }
    }

    /* Channel coupling */
    for (i = map->coupling_steps - 1; i >= 0; --i) {
        float *pcmM = pcm[map->coupling_mag[i]];
        float *pcmA = pcm[map->coupling_ang[i]];

        for (j = 0; j < n / 2; ++j) {
            const float mag = pcmM[j];
            const float ang = pcmA[j];

            if (mag > 0) {
                if (ang > 0) {
                    pcmM[j] = mag;
                    pcmA[j] = mag - ang;
                } else {
                    pcmA[j] = mag;
                    pcmM[j] = mag + ang;
                }
            } else {
                if (ang > 0) {
                    pcmM[j] = mag;
                    pcmA[j] = mag + ang;
                } else {
                    pcmA[j] = mag;
                    pcmM[j] = mag - ang;
                }
            }
        }
    }

    /* The spectral envelope applied, and back to samples */
    for (i = 0; i < channels; ++i) {
        const int submap = map->chmuxlist[i];
        floor1_inverse2(&block, (vorbis_look_floor *)&floor_looks[map->floorsubmap[submap]], floormemo[i], pcm[i]);
        mdct_backward(&mdct[*W], pcm[i], pcm[i]);
    }
    return 1;
}

/* Decodes the packet in desc into out. Its audio is the second half of the
   last block overlapped with the first half of this one, through the
   window of the smaller of the two, as vorbis_synthesis_blockin() does. */
static void DecodePacket(void)
{
    int W = (desc.flags & PS3VORBIS_DESC_LONG) ? 1 : 0;
    int decoded = 0;
    int c, i;

    if (desc.flags & PS3VORBIS_DESC_RESET) {
        state->have_prev = 0;
    }
    if (!(desc.flags & PS3VORBIS_DESC_SILENCE) && desc.bytes <= PS3VORBIS_MAX_PACKET) {
        decoded = DecodeBlock(GetPacket(desc.packet, desc.bytes), desc.bytes, &W);
    }
    if (!decoded) {
        for (c = 0; c < channels; ++c) {
            memset(pcm[c], 0, image->blocksizes[W] * sizeof(float));
        }
    }

    {
        const int pn = (int)image->blocksizes[state->prev_long];
        const int cn = (int)image->blocksizes[W];
        const int small = (pn < cn) ? (int)state->prev_long : W;
        const int ov = (int)image->blocksizes[small] / 2;
        const float *w = windows[small];
        const int a = pn / 4 - ov / 2;
        const int ls = cn / 4 - ov / 2;
        const int frames = pn / 4 + cn / 4;

        for (c = 0; c < channels; ++c) {
            const float *R = overlap[c];
            const float *C = pcm[c];

            if (state->have_prev) {
                float *m = mixed;
                int16_t *o = out + c;

                for (i = 0; i < a; ++i) {
                    *m++ = R[i];
                }
                for (i = 0; i < ov; ++i) {
                    *m++ = R[a + i] * w[ov - 1 - i] + C[ls + i] * w[i];
                }
                for (i = ls + ov; i < cn / 2; ++i) {
                    *m++ = C[i];
                }
                for (i = 0; i < frames; i += 4) {
                    const vec_int4 s = ConvertF32ToS16(*(const vec_float4 *)(mixed + i));
                    o[(i + 0) * channels] = (int16_t)spu_extract(s, 0);
                    if (i + 1 < frames) {
                        o[(i + 1) * channels] = (int16_t)spu_extract(s, 1);
                    }
                    if (i + 2 < frames) {
                        o[(i + 2) * channels] = (int16_t)spu_extract(s, 2);
                    }
                    if (i + 3 < frames) {
                        o[(i + 3) * channels] = (int16_t)spu_extract(s, 3);
                    }
                }
            }
            /* Kept for the next packet */
            memcpy(overlap[c], C + cn / 2, (size_t)(cn / 2) * sizeof(float));
        }
        if (state->have_prev) {
            Put(out, desc.out, ((uint32_t)frames * (uint32_t)channels * sizeof(int16_t) + 15) & ~15U);
        }
    }
    state->prev_long = (uint32_t)W;
    state->have_prev = 1;
}

int cellSpursTaskMain(qword argTask, uint64_t argTaskset)
{
    const uint64_t control_ea = spu_extract((vec_ullong2)argTask, 0);
    const uint64_t done_ea = spu_extract((vec_ullong2)argTask, 1);
    void *volatile_area;
    uint32_t volatile_size;

    (void)argTaskset;
    if (cellSpursGetTaskVolatileArea(&volatile_area, &volatile_size) != CELL_OK) {
        return 1;
    }
    area = (uint8_t *)(((uintptr_t)volatile_area + 127) & ~(uintptr_t)127);
    area_size = volatile_size - (uint32_t)(area - (uint8_t *)volatile_area);

    for (;;) {
        int status;

        cellSpursWaitSignal();
        Get(&control, control_ea, sizeof(control));
        if (control.quit) {
            break;
        }

        /* Whatever was in the volatile area may be gone */
        status = Load();
        done.status = status;
        if (status != PS3VORBIS_STATUS_READY) {
            Put(&done, done_ea, sizeof(done));
            continue;
        }

        while (done.done != control.submitted) {
            Get(&desc, control.ring + (done.done % PS3VORBIS_RING) * sizeof(PS3Vorbis_Desc), sizeof(desc));
            DecodePacket();
            ++done.done;
            Put(&done, done_ea, sizeof(done));

            /* Give way to more important work, such as SDL's mixing */
            if (done.done != control.submitted &&
                (cellSpursTaskPoll() & CELL_SPURS_TASK_POLL_FOUND_WORKLOAD)) {
                SaveState();
                cellSpursYield();
                if (Load() != PS3VORBIS_STATUS_READY) {
                    break; /* can't happen: it fitted a moment ago */
                }
            }
            Get(&control, control_ea, sizeof(control));
        }
        SaveState();
        Put(&done, done_ea, sizeof(done));
    }
    return 0;
}

/* vi: set ts=4 sw=4 expandtab: */
