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

/* What the PPU side of the SPU Vorbis decoder (ps3vorbis.c) and its SPU
   program (spu/ps3vorbis.spu.c) share. Both are big-endian, and only
   fixed-size types are used, so the layouts are the same on both. */

#ifndef PS3VORBIS_SHARED_H
#define PS3VORBIS_SHARED_H

#include <stdint.h>

#define PS3VORBIS_MAX_CHANNELS 8
#define PS3VORBIS_MAX_PACKET   (16 * 1024) /* bigger packets are decoded as silence */
#define PS3VORBIS_RING         8           /* packets queued for the SPU at most */
#define PS3VORBIS_STACK        (16 * 1024) /* the SPU program's stack */
#define PS3VORBIS_MAGIC        0x50535642  /* "PSVB" */

/* The stream's setup, made from its headers by the PPU and copied into the
   SPU's local store, where the SPU program builds libvorbis's structures
   from it. Offsets are from the start of the image, 0 for none, and every
   array starts on a 16 byte boundary. */

typedef struct
{
    uint32_t blockflag;
    uint32_t mapping;
} PS3Vorbis_Mode;

typedef struct
{
    uint32_t dim;
    uint32_t entries;
    uint32_t used_entries;
    uint32_t dec_firsttablen;
    uint32_t dec_maxlength;
    uint32_t valuelist;       /* float[dim * used_entries] */
    uint32_t codelist;        /* uint32_t[used_entries] */
    uint32_t dec_index;       /* int32_t[used_entries] */
    uint32_t dec_codelengths; /* char[used_entries] */
    uint32_t dec_firsttable;  /* uint32_t[1 << dec_firsttablen] */
    uint32_t pad[2];
} PS3Vorbis_Book;

/* Floor type 1: vorbis_info_floor1 and vorbis_look_floor1 */
typedef struct
{
    int32_t partitions;
    int32_t partitionclass[31];
    int32_t class_dim[16];
    int32_t class_subs[16];
    int32_t class_book[16];
    int32_t class_subbook[16][8];
    int32_t mult;
    int32_t postlist[65];
    int32_t posts;
    int32_t n;
    int32_t quant_q;
    int32_t forward_index[65];
    int32_t loneighbor[63];
    int32_t hineighbor[63];
    int32_t pad[2];
} PS3Vorbis_Floor;

/* Residue types 0, 1 and 2: vorbis_info_residue0 and its look */
typedef struct
{
    int32_t type;
    int32_t begin;
    int32_t end;
    int32_t grouping;
    int32_t partitions;
    int32_t partvals;
    int32_t groupbook;
    int32_t stages;
    int32_t secondstages[64];
    int32_t partbooks[64][8]; /* book for each partition class and stage, or -1 */
    int32_t look_partvals;    /* partitions ^ the group book's dim */
    uint32_t decodemap;       /* int32_t[look_partvals * dim] */
    int32_t pad[2];
} PS3Vorbis_Residue;

typedef struct
{
    int32_t submaps;
    int32_t chmuxlist[PS3VORBIS_MAX_CHANNELS];
    int32_t floorsubmap[16];
    int32_t residuesubmap[16];
    int32_t coupling_steps;
    int32_t coupling_mag[256];
    int32_t coupling_ang[256];
    int32_t pad[3];
} PS3Vorbis_Mapping;

typedef struct
{
    int32_t n;
    int32_t log2n;
    float scale;
    uint32_t trig;   /* float[n + n / 4] */
    uint32_t bitrev; /* int32_t[n / 4] */
    uint32_t pad[3];
} PS3Vorbis_Mdct;

typedef struct
{
    uint32_t magic;
    uint32_t size;        /* of the whole image, a multiple of 16 */
    uint32_t channels;
    uint32_t blocksizes[2];
    uint32_t modebits;
    uint32_t modes;
    uint32_t maps;
    uint32_t floors;
    uint32_t residues;
    uint32_t books;
    uint32_t arena;       /* bytes libvorbis's functions allocate for a packet at most */
    uint32_t mode;        /* PS3Vorbis_Mode[modes] */
    uint32_t map;         /* PS3Vorbis_Mapping[maps] */
    uint32_t floor;       /* PS3Vorbis_Floor[floors] */
    uint32_t residue;     /* PS3Vorbis_Residue[residues] */
    uint32_t book;        /* PS3Vorbis_Book[books] */
    uint32_t window[2];   /* float[blocksizes[i] / 2]: the rising half of each window */
    uint32_t pad[1];
    PS3Vorbis_Mdct mdct[2];
} PS3Vorbis_Image;

/* Talking to the SPU program. Each stream has its own SPURS task. The PPU
   writes packets into a ring of descriptors and counts them in 'submitted';
   the task decodes them in order into their output buffers, counting them
   in 'done'. */

typedef struct
{
    uint64_t image;      /* PS3Vorbis_Image */
    uint64_t state;      /* PS3Vorbis_State, then the overlap of each channel */
    uint64_t ring;       /* PS3Vorbis_Desc[PS3VORBIS_RING] */
    uint64_t pad0;
    uint32_t image_size;
    uint32_t submitted;  /* packets given to the task since it started */
    uint32_t quit;
    uint32_t pad[21];
} PS3Vorbis_Control;

#define PS3VORBIS_STATUS_STARTING 0
#define PS3VORBIS_STATUS_READY    1
#define PS3VORBIS_STATUS_BAD      (-1) /* the image isn't right */
#define PS3VORBIS_STATUS_NO_ROOM  (-2) /* the stream needs more local store than there is */

typedef struct
{
    uint32_t done;       /* packets decoded since the task started */
    int32_t status;
    uint32_t ls_needed;  /* bytes of local store the stream needs */
    uint32_t ls_free;    /* bytes there are */
    uint32_t pad[28];
} PS3Vorbis_Done;

#define PS3VORBIS_DESC_RESET    1     /* the first packet after a seek: it only primes the overlap */
#define PS3VORBIS_DESC_SILENCE  2     /* decode as an empty block (the packet is too big) */
#define PS3VORBIS_DESC_LONG     0x100 /* with PS3VORBIS_DESC_SILENCE: a long block */

typedef struct
{
    uint64_t packet;
    uint64_t out;        /* 16 byte aligned, with room for a multiple of 16 bytes */
    uint32_t bytes;
    uint32_t flags;
    uint32_t pad[2];
} PS3Vorbis_Desc;

/* Kept in main memory between packets, followed by the second half of each
   channel's last block (float[blocksizes[1] / 2] each) */
typedef struct
{
    uint32_t have_prev; /* there's a last block to overlap with */
    uint32_t prev_long;
    uint32_t pad[2];
} PS3Vorbis_State;

#endif /* PS3VORBIS_SHARED_H */

/* vi: set ts=4 sw=4 expandtab: */
