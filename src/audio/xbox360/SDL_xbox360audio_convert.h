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

/* Float to 16-bit audio conversion with VMX on the Xbox 360, for SDL's
   audio conversion (SDL_xbox360audio_vmx.c) and the decoder DLLs
   (extra/SDL2_mixer-2.8.2/Xbox360/dll). It doesn't use SDL, so they can
   include it. It's the PS3's SDL_ps3audio_convert.h with the XDK's
   intrinsics.

   Samples are scaled by 32768, rounded to the nearest integer (halfway
   values to the even one) and clamped to -32768..32767, which gives the
   same results as SDL_Convert_F32_to_S16_Scalar() for samples from -384 to
   384. Converting through a float register to an integer one stalls the
   CPU for each sample; VMX does it eight at a time without that. */

#ifndef SDL_xbox360audio_convert_h_
#define SDL_xbox360audio_convert_h_

#include <stddef.h>
#include <vectorintrinsics.h>

/* One sample, as SDL_Convert_F32_to_S16_Scalar() does it */
static __inline short XBOX360_ConvertSampleF32ToS16(float sample)
{
    union
    {
        float f;
        unsigned int u;
    } x;
    unsigned int y, z;

    x.f = sample + 384.0f;
    y = x.u - 0x43C00000u;
    z = 0x7FFFu - (y ^ (0u - (y >> 31)));
    y = y ^ (z & (0u - (z >> 31)));
    return (short)(y & 0xFFFF);
}

/* Four floats from anywhere 4-byte aligned */
static __inline __vector4 XBOX360_LoadF32x4(const float *p)
{
    return __vperm(__lvx(p, 0), __lvx(p, 15), __lvsl(p, 0));
}

/* Eight samples, from two vectors */
static __inline __vector4 XBOX360_ConvertF32x8ToS16(__vector4 a, __vector4 b)
{
    __vector4 scale;

    scale.v[0] = scale.v[1] = scale.v[2] = scale.v[3] = 32768.0f;
    return __vpkswss(__vctsxs(__vrfin(__vmulfp(a, scale)), 0),
                     __vctsxs(__vrfin(__vmulfp(b, scale)), 0)); /* clamps */
}

/* count samples from src to dst. They can be the same buffer, converted in
   place; otherwise they mustn't overlap. */
static __inline void XBOX360_ConvertF32ToS16(short *dst, const float *src, int count)
{
    int i = 0;

    /* Up to where dst is aligned */
    while (i < count && ((size_t)(dst + i) & 15)) {
        dst[i] = XBOX360_ConvertSampleF32ToS16(src[i]);
        ++i;
    }
    /* In place, each block is written after the samples in it were read */
    for (; i + 8 <= count; i += 8) {
        const __vector4 a = XBOX360_LoadF32x4(src + i);
        const __vector4 b = XBOX360_LoadF32x4(src + i + 4);
        __stvx(XBOX360_ConvertF32x8ToS16(a, b), dst + i, 0);
    }
    for (; i < count; ++i) {
        dst[i] = XBOX360_ConvertSampleF32ToS16(src[i]);
    }
}

/* frames frames from channels separate planes (as libvorbis gives them)
   into interleaved samples */
static __inline void XBOX360_ConvertPlanarF32ToS16(short *dst, float *const *planes, int channels, int frames)
{
    int i = 0, c;

    if (channels == 1) {
        XBOX360_ConvertF32ToS16(dst, planes[0], frames);
        return;
    }
    if (channels == 2) {
        const float *left = planes[0];
        const float *right = planes[1];

        /* Up to where dst is aligned, if it can be */
        while (i < frames && ((size_t)(dst + 2 * i) & 15) && !((size_t)dst & 3)) {
            dst[2 * i] = XBOX360_ConvertSampleF32ToS16(left[i]);
            dst[2 * i + 1] = XBOX360_ConvertSampleF32ToS16(right[i]);
            ++i;
        }
        if (!((size_t)(dst + 2 * i) & 15)) {
            for (; i + 8 <= frames; i += 8) {
                const __vector4 l = XBOX360_ConvertF32x8ToS16(XBOX360_LoadF32x4(left + i), XBOX360_LoadF32x4(left + i + 4));
                const __vector4 r = XBOX360_ConvertF32x8ToS16(XBOX360_LoadF32x4(right + i), XBOX360_LoadF32x4(right + i + 4));
                __stvx(__vmrghh(l, r), dst + 2 * i, 0);
                __stvx(__vmrglh(l, r), dst + 2 * i, 16);
            }
        }
    }
    for (; i < frames; ++i) {
        for (c = 0; c < channels; ++c) {
            dst[i * channels + c] = XBOX360_ConvertSampleF32ToS16(planes[c][i]);
        }
    }
}

#endif /* SDL_xbox360audio_convert_h_ */

/* vi: set ts=4 sw=4 expandtab: */
