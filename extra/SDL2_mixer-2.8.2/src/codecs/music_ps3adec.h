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

/* This file supports playing MP3 and MP2 files with the PS3 firmware decoders */

#include "music.h"

/* "0" decodes everything on the PPU instead, with SDL_mixer's other
   decoders. Checked when each file is opened; default "1". */
#define SDL_MIXER_HINT_PS3_SPU_DECODING "SDL_MIXER_PS3_SPU_DECODING"

extern Mix_MusicInterface Mix_MusicInterface_PS3ADEC;

/* vi: set ts=4 sw=4 expandtab: */
