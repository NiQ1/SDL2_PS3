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

/* What flac.xex exports: the functions music_flac.c loads */

#include "SDL_x360dll.h"

#include <stddef.h>

/* flac's config.h defines FLAC__NO_DLL, without which FLAC/export.h
   declares the functions as imports from a DLL */
#include "config.h"
#include <FLAC/stream_decoder.h>

#define EXPORT(f) { #f, (void *)f }

const SDL_X360DLLExport SDL_X360DLL_exports[] = {
    EXPORT(FLAC__stream_decoder_new),
    EXPORT(FLAC__stream_decoder_delete),
    EXPORT(FLAC__stream_decoder_init_stream),
    EXPORT(FLAC__stream_decoder_init_ogg_stream),
    EXPORT(FLAC__stream_decoder_finish),
    EXPORT(FLAC__stream_decoder_flush),
    EXPORT(FLAC__stream_decoder_process_single),
    EXPORT(FLAC__stream_decoder_process_until_end_of_metadata),
    EXPORT(FLAC__stream_decoder_process_until_end_of_stream),
    EXPORT(FLAC__stream_decoder_seek_absolute),
    EXPORT(FLAC__stream_decoder_get_state),
    EXPORT(FLAC__stream_decoder_get_total_samples),
    EXPORT(FLAC__stream_decoder_set_metadata_respond),
    { NULL, NULL }
};

/* vi: set ts=4 sw=4 expandtab: */
