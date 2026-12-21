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

/* 16-bit to and from float audio conversion with VMX on the PS3's PPU, shared by
   SDL's audio converter (SDL_ps3audio_spu.c) and the decoder modules
   (extra/SDL2_mixer-2.8.2/PS3/prx). It doesn't use SDL, so the modules can
   include it.

   Samples are scaled by 32768, rounded to the nearest integer (halfway
   values to the even one) and clamped to -32768..32767, which gives the
   same results as SDL_Convert_F32_to_S16_Scalar() for samples from -384 to
   384. Converting through a float register to an integer one stalls the PPU
   for each sample; VMX does it eight at a time without that. */

#ifndef SDL_ps3audio_convert_h_
#define SDL_ps3audio_convert_h_

#include <stdint.h>
#include <altivec.h>

/* One sample, as SDL_Convert_F32_to_S16_Scalar() does it */
static inline int16_t PS3_ConvertSampleF32ToS16(float sample)
{
    union
    {
        float f;
        uint32_t u;
    } x;
    uint32_t y, z;

    x.f = sample + 384.0f;
    y = x.u - 0x43C00000u;
    z = 0x7FFFu - (y ^ (0u - (y >> 31)));
    y = y ^ (z & (0u - (z >> 31)));
    return (int16_t)(y & 0xFFFF);
}

/* Four floats from anywhere 4-byte aligned */
static inline vector float PS3_LoadF32x4(const float *p)
{
    return vec_perm(vec_ld(0, p), vec_ld(15, p), vec_lvsl(0, p));
}

/* Eight samples, from two vectors */
static inline vector signed short PS3_ConvertF32x8ToS16(vector float a, vector float b)
{
    const vector float scale = (vector float){ 32768.0f, 32768.0f, 32768.0f, 32768.0f };
    const vector float zero = (vector float){ 0.0f, 0.0f, 0.0f, 0.0f };
    const vector signed int ia = vec_cts(vec_round(vec_madd(a, scale, zero)), 0);
    const vector signed int ib = vec_cts(vec_round(vec_madd(b, scale, zero)), 0);

    return vec_packs(ia, ib); /* clamps */
}

/* count samples from src to dst. They can be the same buffer, converted in
   place; otherwise they mustn't overlap. */
static inline void PS3_ConvertF32ToS16(int16_t *dst, const float *src, int count)
{
    int i = 0;

    /* Up to where dst is aligned */
    while (i < count && ((uintptr_t)(dst + i) & 15)) {
        dst[i] = PS3_ConvertSampleF32ToS16(src[i]);
        ++i;
    }
    /* In place, each block is written after the samples in it were read */
    for (; i + 8 <= count; i += 8) {
        const vector float a = PS3_LoadF32x4(src + i);
        const vector float b = PS3_LoadF32x4(src + i + 4);
        vec_st(PS3_ConvertF32x8ToS16(a, b), 0, dst + i);
    }
    for (; i < count; ++i) {
        dst[i] = PS3_ConvertSampleF32ToS16(src[i]);
    }
}

/* One sample, as SDL_Convert_S16_to_F32_Scalar() does it. It goes through
   memory, which stalls the PPU, so it's only for the ends of a buffer. */
static inline float PS3_ConvertSampleS16ToF32(int16_t sample)
{
    union
    {
        uint32_t u;
        float f;
    } x;

    x.u = (uint16_t)sample ^ 0x43808000u;
    return x.f - 257.0f;
}

/* count samples from src to the floats at dst: sample / 32768, which is
   exact, as SDL_Convert_S16_to_F32_Scalar() gives. They can be the same
   buffer, converted in place: the floats take twice the room, so it goes
   from the end backwards, and each block's samples are read before
   anything is written over them. Otherwise they mustn't overlap. */
static inline void PS3_ConvertS16ToF32(float *dst, const int16_t *src, int count)
{
    int i = count;

    /* Down to where dst is aligned */
    while (i > 0 && ((uintptr_t)(dst + i) & 15)) {
        --i;
        dst[i] = PS3_ConvertSampleS16ToF32(src[i]);
    }
    for (; i >= 8; i -= 8) {
        const int16_t *p = src + i - 8;
        const vector signed short s = vec_perm(vec_ld(0, p), vec_ld(15, p), vec_lvsl(0, p));

        vec_st(vec_ctf(vec_unpackh(s), 15), 0, dst + i - 8);
        vec_st(vec_ctf(vec_unpackl(s), 15), 16, dst + i - 8);
    }
    while (i > 0) {
        --i;
        dst[i] = PS3_ConvertSampleS16ToF32(src[i]);
    }
}

/* frames frames from channels separate planes (as libvorbis gives them)
   into interleaved samples */
static inline void PS3_ConvertPlanarF32ToS16(int16_t *dst, float *const *planes, int channels, int frames)
{
    int i = 0, c;

    if (channels == 1) {
        PS3_ConvertF32ToS16(dst, planes[0], frames);
        return;
    }
    if (channels == 2) {
        const float *left = planes[0];
        const float *right = planes[1];

        /* Up to where dst is aligned, if it can be */
        while (i < frames && ((uintptr_t)(dst + 2 * i) & 15) && !((uintptr_t)dst & 3)) {
            dst[2 * i] = PS3_ConvertSampleF32ToS16(left[i]);
            dst[2 * i + 1] = PS3_ConvertSampleF32ToS16(right[i]);
            ++i;
        }
        if (!((uintptr_t)(dst + 2 * i) & 15)) {
            for (; i + 8 <= frames; i += 8) {
                const vector signed short l = PS3_ConvertF32x8ToS16(PS3_LoadF32x4(left + i), PS3_LoadF32x4(left + i + 4));
                const vector signed short r = PS3_ConvertF32x8ToS16(PS3_LoadF32x4(right + i), PS3_LoadF32x4(right + i + 4));
                vec_st(vec_mergeh(l, r), 0, dst + 2 * i);
                vec_st(vec_mergel(l, r), 16, dst + 2 * i);
            }
        }
    }
    for (; i < frames; ++i) {
        for (c = 0; c < channels; ++c) {
            dst[i * channels + c] = PS3_ConvertSampleF32ToS16(planes[c][i]);
        }
    }
}

#endif /* SDL_ps3audio_convert_h_ */

/* vi: set ts=4 sw=4 expandtab: */
