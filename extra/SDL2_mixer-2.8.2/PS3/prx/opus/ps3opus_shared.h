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

/* What the PPU side of the SPU Opus decoder (ps3opus.c) and its SPU program
   (spu/ps3opus.spu.c) share. Both are big-endian, and only fixed-size types
   are used, so the layouts are the same on both. */

#ifndef PS3OPUS_SHARED_H
#define PS3OPUS_SHARED_H

#include <stdint.h>

#define PS3OPUS_MAX_CHANNELS    2
#define PS3OPUS_RING            64          /* frames queued for the SPU at most */
#define PS3OPUS_MAX_FRAME_BYTES 1275        /* the most an Opus frame takes */
#define PS3OPUS_MAX_FRAME       2880        /* samples in a frame at most (60 ms) */
#define PS3OPUS_STACK           (62 * 1024) /* the SPU program's stack, which holds a frame's audio (see spu/ps3opus.spu.c) */

/* Each stream has its own SPURS task, which keeps libopus's decoder state
   in its local store. The PPU splits the packets into frames, puts them in
   a ring of descriptors and counts them in 'submitted'; the task decodes
   them in order into their output buffers, counting them in 'done'. */

typedef struct
{
    uint64_t ring;          /* PS3Opus_Desc[PS3OPUS_RING] */
    uint32_t submitted;     /* frames given to the task since it started */
    uint32_t quit;
    uint32_t channels;
    int32_t gain;           /* the header's output gain, in 1/256 dB */
    uint32_t pad[26];
} PS3Opus_Control;

#define PS3OPUS_STATUS_STARTING 0
#define PS3OPUS_STATUS_READY    1
#define PS3OPUS_STATUS_NO_ROOM  (-1) /* the decoder state is bigger than the room for it */

typedef struct
{
    uint32_t done;          /* frames decoded since the task started */
    int32_t status;
    uint32_t state_needed;  /* bytes of decoder state the stream needs */
    uint32_t state_room;    /* bytes there are */
    uint32_t pad[28];
} PS3Opus_Done;

/* An Opus frame, with the TOC byte of its packet */
typedef struct
{
    uint64_t frame;         /* 16 byte aligned */
    uint64_t out;           /* 16 byte aligned: samples * channels floats */
    uint16_t bytes;
    uint16_t samples;       /* the frame's duration */
    uint8_t toc;
    uint8_t flags;          /* PS3OPUS_DESC_* */
    int16_t result;         /* set by the SPU: samples, or a libopus error */
    uint32_t pad[2];
} PS3Opus_Desc;             /* 32 bytes */

typedef char PS3Opus_DescSize[(sizeof(PS3Opus_Desc) == 32) ? 1 : -1];

#define PS3OPUS_DESC_RESET   1 /* reset the decoder first (after a seek) */
#define PS3OPUS_DESC_SILENCE 2 /* no frame (the packet was broken): silence */

#endif /* PS3OPUS_SHARED_H */

/* vi: set ts=4 sw=4 expandtab: */
