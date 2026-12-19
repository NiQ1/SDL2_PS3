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

/* What SDL_mixer's FLAC playback on the PS3 (src/codecs/music_ps3flac.c)
   and its SPU decoder (spu/ps3flac.spu.c) share. Both are big-endian, and
   only fixed-size types are used, so the layouts are the same on both. */

#ifndef PS3FLAC_SHARED_H
#define PS3FLAC_SHARED_H

#include <stdint.h>

#define PS3FLAC_MAX_CHANNELS 8
#define PS3FLAC_MAX_BPS      24
#define PS3FLAC_RING         8           /* frames queued for the SPU at most */
#define PS3FLAC_STACK        (16 * 1024) /* the SPU program's stack */

/* Each stream has its own SPURS task. The PPU finds the frames, puts them
   in a ring of descriptors and counts them in 'submitted'; the task decodes
   them in order into their output buffers, counting them in 'done'. */

typedef struct
{
    uint64_t ring;          /* PS3Flac_Desc[PS3FLAC_RING] */
    uint32_t submitted;     /* frames given to the task since it started */
    uint32_t quit;
    uint32_t max_bytes;     /* the longest frame given */
    uint32_t max_blocksize;
    uint32_t channels;
    uint32_t pad[25];
} PS3Flac_Control;

#define PS3FLAC_STATUS_STARTING 0
#define PS3FLAC_STATUS_READY    1
#define PS3FLAC_STATUS_NO_ROOM  (-1) /* the stream needs more local store than there is */

typedef struct
{
    uint32_t done;      /* frames decoded since the task started */
    int32_t status;
    uint32_t ls_needed; /* bytes of local store the stream needs */
    uint32_t ls_free;   /* bytes there are */
    uint32_t pad[28];
} PS3Flac_Done;

/* A frame, from the header on; the PPU has checked the header */
typedef struct
{
    uint64_t frame;
    uint64_t out;        /* 16 byte aligned, with room for a multiple of 16 bytes */
    uint32_t bytes;      /* the frame, and maybe more after it */
    uint16_t header;     /* bytes of header */
    uint16_t blocksize;  /* samples in each channel, 65535 at most */
    uint8_t assignment;  /* channel assignment, 0-10 */
    uint8_t bps;         /* bits per sample */
    uint8_t result;      /* set by the SPU: PS3FLAC_RESULT_* */
    uint8_t pad;
    uint32_t pad2;
} PS3Flac_Desc;          /* 32 bytes */

#define PS3FLAC_RESULT_OK    0
#define PS3FLAC_RESULT_ERROR 1 /* broken: the frame is given as silence, as libFLAC does */

#endif /* PS3FLAC_SHARED_H */

/* vi: set ts=4 sw=4 expandtab: */
