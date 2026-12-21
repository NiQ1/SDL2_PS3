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

/* What vorbis.xex exports: the functions music_ogg.c loads.

   Its ov_read() is one that converts the decoded audio to 16-bit with VMX
   (see SDL_xbox360audio_convert.h): libvorbis's own conversion calls
   floor() for every sample, as it has no fast way to round on this
   compiler. */

#include "SDL_x360dll.h"
#include "SDL_xbox360audio_convert.h"

#include <stddef.h>

#define OV_EXCLUDE_STATIC_CALLBACKS
#include <vorbis/vorbisfile.h>

/* ov_read() for signed 16-bit big-endian samples, which SDL_mixer asks for;
   libvorbis's own does anything else */
static long XBOX360_ov_read(OggVorbis_File *vf, char *buffer, int length, int bigendianp, int word, int sgned, int *bitstream)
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
    XBOX360_ConvertPlanarF32ToS16((short *)buffer, pcm, channels, (int)frames);
    return frames * 2 * channels;
}

#define EXPORT(f) { #f, (void *)f }

const SDL_X360DLLExport SDL_X360DLL_exports[] = {
    EXPORT(ov_clear),
    EXPORT(ov_info),
    EXPORT(ov_comment),
    EXPORT(ov_open_callbacks),
    EXPORT(ov_pcm_total),
    { "ov_read", (void *)XBOX360_ov_read },
    EXPORT(ov_time_seek),
    EXPORT(ov_time_tell),
    EXPORT(ov_time_total),
    EXPORT(ov_pcm_seek),
    EXPORT(ov_pcm_tell),
    { NULL, NULL }
};

/* vi: set ts=4 sw=4 expandtab: */
