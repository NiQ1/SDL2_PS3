/*
  Simple DirectMedia Layer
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
#include "../../SDL_internal.h"

#ifndef SDL_PS3convert_h_
#define SDL_PS3convert_h_

/* Pixel conversion for the PS3 renderer, with VMX. SDL_ConvertPixels() is
   slow on the PPU. The RSX converts most pixels read back in another format
   itself, as PS3_GetPackLayout() describes; the CPU converts the rest, and
   updates in a format the RSX can neither read nor draw in (there are none
   in SDL 2 now). The results are SDL_ConvertPixels()'s, except for RGB332,
   which SDL_ConvertPixels() can't make (see SDL_PS3convert.c). */

/* How pixels are laid out in a format, for the RSX to write them */
typedef enum
{
    PS3_PACK_BYTES32, /* a byte for each slot, in memory order */
    PS3_PACK_BYTES24, /* the same, in 3 bytes */
    PS3_PACK_16,      /* 16 bit pixels with 4 fields of 'bits', highest first */
    PS3_PACK_8,       /* the same in 8 bits */
    PS3_PACK_WIDE     /* ARGB2101010: alpha, red, green and blue slots */
} PS3_PackKind;

/* What a slot gets */
#define PS3_SLOT_A     0  /* alpha, 0xFF from a source without it */
#define PS3_SLOT_R     1
#define PS3_SLOT_G     2
#define PS3_SLOT_B     3
#define PS3_SLOT_ZERO  4
#define PS3_SLOT_ONES  5
#define PS3_SLOT_RAW   6  /* the source's own padding byte */
#define PS3_SLOT_KEEP  7  /* left as it was in the destination */

typedef struct
{
    PS3_PackKind kind;
    int slots[4];
    int bits[4]; /* PS3_PACK_16 and PS3_PACK_8: 0 for an unused field */
} PS3_PackLayout;

/* How pixels converted from 'src_format' (ARGB8888 or RGB888) to
   'dst_format' are laid out, padding as SDL_ConvertPixels() would do it.
   SDL_FALSE when the RSX can't make them (formats that aren't RGB) */
extern SDL_bool PS3_GetPackLayout(Uint32 src_format, Uint32 dst_format, PS3_PackLayout *pack);

/* Whether PS3_ConvertPixels() converts this format itself: any format but
   palettized and YUV ones */
extern SDL_bool PS3_CanConvertFormat(Uint32 format);

/* Like SDL_ConvertPixels(), which does the formats it can't. Without
   exact_padding, the padding byte of 32 bit formats without alpha is 0;
   with it, it's what SDL_ConvertPixels() would leave there. */
extern int PS3_ConvertPixels(int width, int height,
                             Uint32 src_format, const void *src, int src_pitch,
                             Uint32 dst_format, void *dst, int dst_pitch, SDL_bool exact_padding);

#endif /* SDL_PS3convert_h_ */

/* vi: set ts=4 sw=4 expandtab: */
