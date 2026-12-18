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

/* What vorbis.sprx exports: the vorbisfile functions music_ogg.c loads, and
   for music_ps3vorbis.c, libogg and the SPU decoder (ps3vorbis.h).

   Its ov_read() is one that converts the decoded audio to 16-bit with VMX
   (see SDL_ps3audio_convert.h): libvorbis's own conversion calls floor() for
   every sample, which took more than 40% of the decoding time. */

#include "SDL_ps3prx.h"
#include "SDL_ps3audio_convert.h"

#define OV_EXCLUDE_STATIC_CALLBACKS
#include <vorbis/vorbisfile.h>
#include "ps3vorbis.h"

extern PS3Vorbis_Decoder *PS3Vorbis_Open(struct CellSpurs *spurs, ogg_packet *headers[3], int *error);
extern vorbis_info *PS3Vorbis_Info(PS3Vorbis_Decoder *decoder);
extern vorbis_comment *PS3Vorbis_Comment(PS3Vorbis_Decoder *decoder);
extern long PS3Vorbis_PacketBlocksize(PS3Vorbis_Decoder *decoder, ogg_packet *op);
extern int PS3Vorbis_Decode(PS3Vorbis_Decoder *decoder, ogg_packet *op);
extern int PS3Vorbis_GetPcm(PS3Vorbis_Decoder *decoder, const short **pcm);
extern int PS3Vorbis_Queued(PS3Vorbis_Decoder *decoder);
extern int PS3Vorbis_Reset(PS3Vorbis_Decoder *decoder);
extern void PS3Vorbis_Close(PS3Vorbis_Decoder *decoder);

/* ov_read() for signed 16-bit big-endian samples, which SDL_mixer asks for;
   libvorbis's own does anything else */
static long PS3_ov_read(OggVorbis_File *vf, char *buffer, int length, int bigendianp, int word, int sgned, int *bitstream)
{
    vorbis_info *vi;
    float **pcm;
    long frames;
    int channels;

    if (!bigendianp || word != 2 || !sgned) {
        return ov_read(vf, buffer, length, bigendianp, word, sgned, bitstream);
    }

    /* Have libvorbis decode the next packet if it needs one, without taking
       any of its audio, so that the channels are those of the stream (in a
       chained file) the audio comes from */
    frames = ov_read_float(vf, NULL, 0, bitstream);
    if (frames < 0) {
        return frames;
    }
    vi = ov_info(vf, -1);
    if (!vi) {
        return OV_EINVAL;
    }
    channels = vi->channels;
    if (channels < 1 || channels > 255 || length < 2 * channels) {
        return OV_EINVAL; /* as ov_read() */
    }

    frames = ov_read_float(vf, &pcm, length / (2 * channels), bitstream);
    if (frames <= 0) {
        return frames; /* 0 at the end */
    }
    PS3_ConvertPlanarF32ToS16((int16_t *)buffer, pcm, channels, (int)frames);
    return frames * 2 * channels;
}

#define EXPORT(f) { #f, (void *)f }

const SDL_PS3PRXExport SDL_PS3PRX_exports[] = {
    EXPORT(ov_clear),
    EXPORT(ov_info),
    EXPORT(ov_comment),
    EXPORT(ov_open_callbacks),
    EXPORT(ov_pcm_total),
    { "ov_read", (void *)PS3_ov_read },
    EXPORT(ov_time_seek),
    EXPORT(ov_time_tell),
    EXPORT(ov_time_total),
    EXPORT(ov_pcm_seek),
    EXPORT(ov_pcm_tell),

    EXPORT(ogg_sync_init),
    EXPORT(ogg_sync_clear),
    EXPORT(ogg_sync_reset),
    EXPORT(ogg_sync_buffer),
    EXPORT(ogg_sync_wrote),
    EXPORT(ogg_sync_pageseek),
    EXPORT(ogg_sync_pageout),
    EXPORT(ogg_stream_init),
    EXPORT(ogg_stream_clear),
    EXPORT(ogg_stream_reset_serialno),
    EXPORT(ogg_stream_pagein),
    EXPORT(ogg_stream_packetout),
    EXPORT(ogg_page_serialno),
    EXPORT(ogg_page_granulepos),
    EXPORT(ogg_page_bos),
    EXPORT(ogg_page_eos),
    EXPORT(ogg_page_continued),
    EXPORT(vorbis_synthesis_idheader),

    EXPORT(PS3Vorbis_Open),
    EXPORT(PS3Vorbis_Info),
    EXPORT(PS3Vorbis_Comment),
    EXPORT(PS3Vorbis_PacketBlocksize),
    EXPORT(PS3Vorbis_Decode),
    EXPORT(PS3Vorbis_GetPcm),
    EXPORT(PS3Vorbis_Queued),
    EXPORT(PS3Vorbis_Reset),
    EXPORT(PS3Vorbis_Close),
    { NULL, NULL }
};

/* vi: set ts=4 sw=4 expandtab: */
