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

/* What mpg123.sprx exports: the functions music_mpg123.c loads, under the
   names it asks for (some are macros for other names in mpg123.h) */

#include "SDL_ps3prx.h"

#include <sys/types.h>
#include <mpg123.h>

#define EXPORT(f) { #f, (void *)f }

const SDL_PS3PRXExport SDL_PS3PRX_exports[] = {
    EXPORT(mpg123_close),
    EXPORT(mpg123_delete),
    EXPORT(mpg123_exit),
    EXPORT(mpg123_format),
    EXPORT(mpg123_format_none),
    EXPORT(mpg123_getformat),
    EXPORT(mpg123_init),
    EXPORT(mpg123_new),
    EXPORT(mpg123_strerror),
    EXPORT(mpg123_plain_strerror),
    EXPORT(mpg123_rates),
    EXPORT(mpg123_read),
#if (MPG123_API_VERSION >= 49)
    EXPORT(mpg123_open_handle64),
    EXPORT(mpg123_reader64),
    EXPORT(mpg123_seek64),
    EXPORT(mpg123_tell64),
    EXPORT(mpg123_length64),
#else
    EXPORT(mpg123_open_handle),
    EXPORT(mpg123_replace_reader_handle),
    EXPORT(mpg123_seek),
    EXPORT(mpg123_tell),
    EXPORT(mpg123_length),
#endif
    { NULL, NULL }
};

/* vi: set ts=4 sw=4 expandtab: */
