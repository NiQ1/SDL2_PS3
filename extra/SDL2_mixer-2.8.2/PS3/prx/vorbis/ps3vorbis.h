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

/* The SPU Vorbis decoder in vorbis.sprx (ps3vorbis.c), used by SDL_mixer's
   music_ps3vorbis.c. Like the firmware's audio decoders, it takes one packet
   at a time and decodes on an SPU, in a SPURS instance it's given, while the
   caller does other work; the caller finds the packets in the Ogg stream
   and takes the audio when it needs it. */

#ifndef PS3VORBIS_H
#define PS3VORBIS_H

#include <ogg/ogg.h>
#include <vorbis/codec.h>
#include "ps3vorbis_shared.h" /* PS3VORBIS_RING and PS3VORBIS_MAX_CHANNELS */

struct CellSpurs;
typedef struct PS3Vorbis_Decoder PS3Vorbis_Decoder;

/* Errors */
#define PS3VORBIS_ERROR_HEADER      (-1) /* the headers aren't Vorbis */
#define PS3VORBIS_ERROR_UNSUPPORTED (-2) /* a stream this decoder doesn't take */
#define PS3VORBIS_ERROR_MEMORY      (-3)
#define PS3VORBIS_ERROR_SPU         (-4) /* the SPU task couldn't be started, or stopped answering */
#define PS3VORBIS_ERROR_NOTHING     (-5) /* no packet is being decoded */

/* Results of PS3Vorbis_Decode() */
#define PS3VORBIS_QUEUED  1
#define PS3VORBIS_FULL    0 /* take some audio first */
#define PS3VORBIS_SKIPPED 2 /* not an audio packet of this stream; it gives no audio */

/* Takes the stream's three header packets. Streams with floor 0, more than
   PS3VORBIS_MAX_CHANNELS channels or that need more of the SPU's local store
   than it has give PS3VORBIS_ERROR_UNSUPPORTED. */
typedef PS3Vorbis_Decoder *(*PS3Vorbis_OpenFunc)(struct CellSpurs *spurs, ogg_packet *headers[3], int *error);
typedef vorbis_info *(*PS3Vorbis_InfoFunc)(PS3Vorbis_Decoder *decoder);
typedef vorbis_comment *(*PS3Vorbis_CommentFunc)(PS3Vorbis_Decoder *decoder);

/* As vorbis_packet_blocksize() */
typedef long (*PS3Vorbis_PacketBlocksizeFunc)(PS3Vorbis_Decoder *decoder, ogg_packet *op);

/* Gives the decoder a packet. After a reset (and at the start), the first
   packet gives no audio; each after it gives the second half of the last
   block overlapped with the first half of its own. */
typedef int (*PS3Vorbis_DecodeFunc)(PS3Vorbis_Decoder *decoder, ogg_packet *op);

/* Waits for the oldest packet given to be decoded, and points pcm at its
   audio: 16-bit samples, interleaved, in Vorbis's channel order. Returns the
   number of frames, which stays there until PS3VORBIS_RING more packets are
   given, or a negative error. */
typedef int (*PS3Vorbis_GetPcmFunc)(PS3Vorbis_Decoder *decoder, const short **pcm);

/* Packets given and not taken yet */
typedef int (*PS3Vorbis_QueuedFunc)(PS3Vorbis_Decoder *decoder);

/* Drops the packets given and not taken; the next one starts afresh */
typedef int (*PS3Vorbis_ResetFunc)(PS3Vorbis_Decoder *decoder);

typedef void (*PS3Vorbis_CloseFunc)(PS3Vorbis_Decoder *decoder);

#endif /* PS3VORBIS_H */

/* vi: set ts=4 sw=4 expandtab: */
