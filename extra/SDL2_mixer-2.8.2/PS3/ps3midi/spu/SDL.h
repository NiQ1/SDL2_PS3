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

/* The little of SDL that Timidity's mix.c, tables.c and output.c use, for
   building them into the SPU player (ps3midi.spu.c) */

#ifndef PS3MIDI_SPU_SDL_H
#define PS3MIDI_SPU_SDL_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <math.h>

typedef int8_t Sint8;
typedef uint8_t Uint8;
typedef int16_t Sint16;
typedef uint16_t Uint16;
typedef int32_t Sint32;
typedef uint32_t Uint32;
typedef int64_t Sint64;
typedef uint64_t Uint64;

typedef struct SDL_RWops SDL_RWops;
typedef struct SDL_AudioSpec SDL_AudioSpec;

#define SDL_LIL_ENDIAN 1234
#define SDL_BIG_ENDIAN 4321
#define SDL_BYTEORDER  SDL_BIG_ENDIAN

#define SDL_INLINE inline
#define SDL_sin    sin
#define SDL_memset memset
static inline Uint16 SDL_Swap16(Uint16 x)
{
    return (Uint16)((x << 8) | (x >> 8));
}

static inline Uint32 SDL_Swap32(Uint32 x)
{
    return (x << 24) | ((x << 8) & 0x00FF0000U) | ((x >> 8) & 0x0000FF00U) | (x >> 24);
}

#endif /* PS3MIDI_SPU_SDL_H */

/* vi: set ts=4 sw=4 expandtab: */
