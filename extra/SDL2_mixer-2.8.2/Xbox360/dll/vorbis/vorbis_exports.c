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

/* What vorbis.xex exports: the functions music_ogg.c loads */

#include "SDL_x360dll.h"

#include <stddef.h>

#define OV_EXCLUDE_STATIC_CALLBACKS
#include <vorbis/vorbisfile.h>

#define EXPORT(f) { #f, (void *)f }

const SDL_X360DLLExport SDL_X360DLL_exports[] = {
    EXPORT(ov_clear),
    EXPORT(ov_info),
    EXPORT(ov_comment),
    EXPORT(ov_open_callbacks),
    EXPORT(ov_pcm_total),
    EXPORT(ov_read),
    EXPORT(ov_time_seek),
    EXPORT(ov_time_tell),
    EXPORT(ov_time_total),
    EXPORT(ov_pcm_seek),
    EXPORT(ov_pcm_tell),
    { NULL, NULL }
};

/* vi: set ts=4 sw=4 expandtab: */
