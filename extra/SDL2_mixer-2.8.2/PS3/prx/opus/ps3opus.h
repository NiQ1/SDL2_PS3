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

/* The SPU Opus decoder in opus.sprx, which SDL_mixer's music_ps3opus.c uses
   (with SDL_LoadFunction()): libopus's decoder, running as a SPURS task in
   SDL's SPURS instance. Packets are given to it in order; it decodes them in
   the background, and their audio (float samples, as opus_decode_float()
   gives) is taken in the same order. */

#ifndef PS3OPUS_H
#define PS3OPUS_H

#include "ps3opus_shared.h"

struct CellSpurs;
typedef struct PS3Opus_Decoder PS3Opus_Decoder;

#define PS3OPUS_PACKETS 8 /* packets queued at most */

/* PS3Opus_Decode() results */
#define PS3OPUS_QUEUED  0
#define PS3OPUS_FULL    1 /* take some audio first */

#define PS3OPUS_ERROR_MEMORY      (-1)
#define PS3OPUS_ERROR_SPU         (-2) /* the SPU task couldn't be started, or stopped */
#define PS3OPUS_ERROR_UNSUPPORTED (-3) /* the SPU decoder doesn't take the stream */
#define PS3OPUS_ERROR_NOTHING     (-4) /* no packet is queued */
#define PS3OPUS_ERROR_PACKET      (-5) /* the packet has no audio */

/* channels: 1 or 2; gain: the header's output gain (in 1/256 dB) */
typedef PS3Opus_Decoder *(*PS3Opus_OpenFunc)(struct CellSpurs *spurs, int channels, int gain, int *error);
/* Queues a packet: PS3OPUS_QUEUED, PS3OPUS_FULL, or an error. A packet that
   doesn't decode is given as silence. */
typedef int (*PS3Opus_DecodeFunc)(PS3Opus_Decoder *d, const unsigned char *packet, int bytes);
/* The audio of the oldest packet queued, waiting for it: its sample frames,
   or an error */
typedef int (*PS3Opus_GetPcmFunc)(PS3Opus_Decoder *d, const float **pcm);
/* Drops the queued packets; the next one is decoded from a reset decoder */
typedef int (*PS3Opus_ResetFunc)(PS3Opus_Decoder *d);
typedef void (*PS3Opus_CloseFunc)(PS3Opus_Decoder *d);

PS3Opus_Decoder *PS3Opus_Open(struct CellSpurs *spurs, int channels, int gain, int *error);
int PS3Opus_Decode(PS3Opus_Decoder *d, const unsigned char *packet, int bytes);
int PS3Opus_GetPcm(PS3Opus_Decoder *d, const float **pcm);
int PS3Opus_Reset(PS3Opus_Decoder *d);
void PS3Opus_Close(PS3Opus_Decoder *d);

#endif /* PS3OPUS_H */

/* vi: set ts=4 sw=4 expandtab: */
