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
   slow on the PPU, and the renderer converts whenever the RSX can't read a
   format (24 bit, RGB332, ARGB2101010), and when pixels are read back in
   another format. (Render target updates in formats the RSX reads are
   converted by the RSX, drawing them in.) The results are SDL_ConvertPixels()'s, except for RGB332,
   which SDL_ConvertPixels() can't make (see SDL_PS3convert.c). */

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
