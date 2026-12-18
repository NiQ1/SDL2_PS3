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

/* What opus.sprx exports: the opusfile functions music_opus.c loads */

#include "SDL_ps3prx.h"

#include <ogg/ogg.h>
#include <opusfile.h>
#include <opus.h>
#include "ps3opus.h"

#define EXPORT(f) { #f, (void *)f }

const SDL_PS3PRXExport SDL_PS3PRX_exports[] = {
    EXPORT(op_open_callbacks),
    EXPORT(op_tags),
    EXPORT(op_free),
    EXPORT(op_head),
    EXPORT(op_seekable),
    EXPORT(op_read_float),
    EXPORT(op_pcm_seek),
    EXPORT(op_pcm_tell),
    EXPORT(op_pcm_total),
    /* For SDL_mixer's SPU decoding (music_ps3opus.c), which reads the Ogg
       pages itself */
    EXPORT(ogg_sync_init),
    EXPORT(ogg_sync_clear),
    EXPORT(ogg_sync_reset),
    EXPORT(ogg_sync_buffer),
    EXPORT(ogg_sync_wrote),
    EXPORT(ogg_sync_pageseek),
    EXPORT(ogg_stream_init),
    EXPORT(ogg_stream_clear),
    EXPORT(ogg_stream_reset_serialno),
    EXPORT(ogg_stream_pagein),
    EXPORT(ogg_stream_packetout),
    EXPORT(ogg_page_serialno),
    EXPORT(ogg_page_granulepos),
    EXPORT(ogg_page_bos),
    EXPORT(ogg_page_eos),
    EXPORT(opus_head_parse),
    EXPORT(opus_tags_parse),
    EXPORT(opus_tags_clear),
    EXPORT(opus_packet_get_nb_samples),
    EXPORT(PS3Opus_Open),
    EXPORT(PS3Opus_Decode),
    EXPORT(PS3Opus_GetPcm),
    EXPORT(PS3Opus_Reset),
    EXPORT(PS3Opus_Close),
    { NULL, NULL }
};

/* vi: set ts=4 sw=4 expandtab: */
