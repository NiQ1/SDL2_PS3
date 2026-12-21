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

#if defined(SDL_AUDIO_DRIVER_XBOX360) && defined(SDL_AUDIO_PLATFORM_ACCELERATION)

/* Mixing, resampling and 16-bit to and from float conversion with VMX, on the
   calling thread. They give the same results as SDL's own code (mixing
   exactly; resampling to within float rounding, as the taps are added up
   in another order), four or eight samples at a time.

   The resampler is the PS3's SPU one (src/audio/ps3/spu): the coefficients
   of each phase of the input to output rate ratio are worked out once, and
   the input is copied into a window, padded on both sides, so that taps
   never need checking against its edges. Its tables and window are shared,
   so one thread resamples at a time; another meanwhile leaves the work to
   SDL's own code. */

#include "SDL_audio.h"
#include "SDL_atomic.h"
#include "SDL_hints.h"
#include "../SDL_audio_c.h"
#include "../SDL_audio_resampler_filter.h"
#include "SDL_xbox360audio_convert.h"

#define XBOX360AUDIO_MIN_MIX        64   /* bytes; less isn't worth it */
#define XBOX360AUDIO_MIN_FRAMES     16   /* resampled frames; less isn't worth it */
#define XBOX360AUDIO_MAX_CHANS      8
#define XBOX360AUDIO_TAPS           10   /* input frames s-4 to s+5 for an output frame after frame s */
#define XBOX360AUDIO_MAX_PHASES     1024
#define XBOX360AUDIO_MAX_STEP       64   /* input frames per output frame */
#define XBOX360AUDIO_WINDOW_FLOATS  8192 /* input samples per piece, with the taps around them */
#define XBOX360AUDIO_STAGED_FLOATS  2048 /* output samples per piece */
#define XBOX360AUDIO_SLACK_FLOATS   32   /* read or written past a piece, a vector at a time */

static SDL_SpinLock resample_lock;
static __declspec(align(16)) float coefs[XBOX360AUDIO_MAX_PHASES][12];
static Uint32 steps[XBOX360AUDIO_MAX_PHASES];
static int phase_inrate, phase_outrate;
static Uint32 phases;
static __declspec(align(16)) float window[XBOX360AUDIO_WINDOW_FLOATS + XBOX360AUDIO_SLACK_FLOATS];
static __declspec(align(16)) float staged[XBOX360AUDIO_STAGED_FLOATS + XBOX360AUDIO_SLACK_FLOATS];

static const __declspec(align(16)) Uint32 first_two_mask[4] = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0, 0 };
static const __declspec(align(16)) Uint32 pick_lo_bytes[4] = { 0x00010203, 0x04050607, 0x10111213, 0x14151617 }; /* a0 a1 b0 b1 */
static const __declspec(align(16)) Uint32 pick_hi_bytes[4] = { 0x08090A0B, 0x0C0D0E0F, 0x18191A1B, 0x1C1D1E1F }; /* a2 a3 b2 b3 */

static SDL_bool XBOX360AUDIO_Enabled(void)
{
    return SDL_GetHintBoolean(SDL_HINT_XBOX360_AUDIO_VMX, SDL_TRUE);
}

static __inline __vector4 XBOX360AUDIO_Splat(float f)
{
    __vector4 v;

    v.v[0] = v.v[1] = v.v[2] = v.v[3] = f;
    return v;
}

/* Mixing */

/* As SDL_MixAudioFormat(): (sample * volume) / 128 with C's rounding toward
   zero, added and clamped. Up to the maximum volume, the scaled sample is
   exact in a float, and converting it to an integer rounds toward zero. */
static void XBOX360AUDIO_MixS16(Sint16 *dst, const Sint16 *src, Uint32 count, int volume)
{
    const __vector4 scale = XBOX360AUDIO_Splat((float)volume / (float)SDL_MIX_MAXVOLUME);
    Uint32 i = 0;

    for (; i < count && ((size_t)(dst + i) & 15); ++i) {
        const int sample = dst[i] + (src[i] * volume) / SDL_MIX_MAXVOLUME;
        dst[i] = (Sint16)SDL_clamp(sample, SDL_MIN_SINT16, SDL_MAX_SINT16);
    }
    for (; i + 8 <= count; i += 8) {
        const __vector4 s = __loadunalignedvector(src + i);
        const __vector4 d = __lvx(dst + i, 0);
        const __vector4 hi = __vctsxs(__vmulfp(__vcfsx(__vupkhsh(s), 0), scale), 0);
        const __vector4 lo = __vctsxs(__vmulfp(__vcfsx(__vupklsh(s), 0), scale), 0);

        __stvx(__vpkswss(__vadduwm(__vupkhsh(d), hi), __vadduwm(__vupklsh(d), lo)), dst + i, 0); /* clamps */
    }
    for (; i < count; ++i) {
        const int sample = dst[i] + (src[i] * volume) / SDL_MIX_MAXVOLUME;
        dst[i] = (Sint16)SDL_clamp(sample, SDL_MIN_SINT16, SDL_MAX_SINT16);
    }
}

/* As SDL_MixAudioFormat(): (sample * volume) / 128, rounded after each step,
   added and clamped to the largest float */
static void XBOX360AUDIO_MixF32(float *dst, const float *src, Uint32 count, int volume)
{
    const float fvolume = (float)volume;
    const float fmaxvolume = 1.0f / ((float)SDL_MIX_MAXVOLUME);
    const __vector4 vvolume = XBOX360AUDIO_Splat(fvolume);
    const __vector4 vmaxvolume = XBOX360AUDIO_Splat(fmaxvolume);
    const __vector4 vmax = XBOX360AUDIO_Splat(3.402823466e+38F);
    const __vector4 vmin = XBOX360AUDIO_Splat(-3.402823466e+38F);
    Uint32 i = 0;

    for (; i < count && ((size_t)(dst + i) & 15); ++i) {
        const double sample = (double)((src[i] * fvolume) * fmaxvolume) + (double)dst[i];
        dst[i] = (float)SDL_clamp(sample, -3.402823466e+38F, 3.402823466e+38F);
    }
    for (; i + 4 <= count; i += 4) {
        const __vector4 s = __loadunalignedvector(src + i);
        const __vector4 sum = __vaddfp(__vmulfp(__vmulfp(s, vvolume), vmaxvolume), __lvx(dst + i, 0));

        __stvx(__vmaxfp(__vminfp(sum, vmax), vmin), dst + i, 0);
    }
    for (; i < count; ++i) {
        const double sample = (double)((src[i] * fvolume) * fmaxvolume) + (double)dst[i];
        dst[i] = (float)SDL_clamp(sample, -3.402823466e+38F, 3.402823466e+38F);
    }
}

SDL_bool SDL_PlatformMixAudioFormat(Uint8 *dst, const Uint8 *src, SDL_AudioFormat format, Uint32 len, int volume)
{
    /* SDL_MixAudioFormat() keeps the scaled sample in 16 bits, which only
       gives the same result without overflow up to the maximum volume */
    if (len < XBOX360AUDIO_MIN_MIX || volume <= 0 || volume > SDL_MIX_MAXVOLUME) {
        return SDL_FALSE;
    }
    /* Mixed a block at a time, so the source mustn't be what's written */
    if (src != dst && src < dst + len && dst < src + len) {
        return SDL_FALSE;
    }
    if (format == AUDIO_S16MSB) {
        if (((size_t)dst & 1) || ((size_t)src & 1) || (len & 1) || !XBOX360AUDIO_Enabled()) {
            return SDL_FALSE;
        }
        XBOX360AUDIO_MixS16((Sint16 *)dst, (const Sint16 *)src, len / 2, volume);
        return SDL_TRUE;
    }
    if (format == AUDIO_F32MSB) {
        if (((size_t)dst & 3) || ((size_t)src & 3) || (len & 3) || !XBOX360AUDIO_Enabled()) {
            return SDL_FALSE;
        }
        XBOX360AUDIO_MixF32((float *)dst, (const float *)src, len / 4, volume);
        return SDL_TRUE;
    }
    return SDL_FALSE;
}

/* Resampling */

static Uint32 XBOX360AUDIO_Gcd(Uint32 a, Uint32 b)
{
    while (b) {
        const Uint32 t = a % b;
        a = b;
        b = t;
    }
    return a;
}

/* The coefficients of input frames s-4 to s+5 for each phase, the same as
   SDL_ResampleAudio() uses for its left and right wings, and the input
   frames from each phase to the next */
static void XBOX360AUDIO_MakePhases(int inrate, int outrate)
{
    Uint32 p, fraction = 0;
    int j;

    phases = (Uint32)outrate / XBOX360AUDIO_Gcd((Uint32)inrate, (Uint32)outrate);
    for (p = 0; p < phases; ++p) {
        const int index1 = (int)(fraction * RESAMPLER_SAMPLES_PER_ZERO_CROSSING / (Uint32)outrate);
        const int index2 = (int)(((Uint32)outrate - fraction) * RESAMPLER_SAMPLES_PER_ZERO_CROSSING / (Uint32)outrate);
        const float interpolation1 = (float)fraction / (float)outrate;
        const float interpolation2 = 1.0f - interpolation1;

        /* The last filter entry is zero, so five coefficients a side do */
        for (j = 0; j < 5; ++j) {
            const int left = index1 + j * RESAMPLER_SAMPLES_PER_ZERO_CROSSING;
            const int right = index2 + j * RESAMPLER_SAMPLES_PER_ZERO_CROSSING;
            coefs[p][4 - j] = (left < RESAMPLER_FILTER_SIZE) ? ResamplerFilter[left] + interpolation1 * ResamplerFilterDifference[left] : 0.0f;
            coefs[p][5 + j] = (right < RESAMPLER_FILTER_SIZE) ? ResamplerFilter[right] + interpolation2 * ResamplerFilterDifference[right] : 0.0f;
        }
        coefs[p][10] = coefs[p][11] = 0.0f;
        steps[p] = (Uint32)(((Uint64)fraction + (Uint32)inrate) / (Uint32)outrate);
        fraction = (Uint32)(((Uint64)fraction + (Uint32)inrate) % (Uint32)outrate);
    }
    phase_inrate = inrate;
    phase_outrate = outrate;
}

/* Copies frames first to first + count - 1 of the input into the window,
   where frames before the input come from the left padding (five frames
   before the input, from lpad), the five after it from the right padding,
   and any after those are silent; the slack after them is silent too. */
static const float *XBOX360AUDIO_LoadWindow(int first, Uint32 count, int chans, const float *lpad, const float *rpad,
                                            const float *inbuf, int inframes)
{
    const int end = first + (int)count;
    float *w = window;
    int t = first, upto;

    if (t < 0) {
        upto = SDL_min(end, 0);
        SDL_memcpy(w, lpad + (t + 5) * chans, (size_t)(upto - t) * chans * sizeof(float));
        w += (upto - t) * chans;
        t = upto;
    }
    if (t < end && t < inframes) {
        upto = SDL_min(end, inframes);
        SDL_memcpy(w, inbuf + (size_t)t * chans, (size_t)(upto - t) * chans * sizeof(float));
        w += (upto - t) * chans;
        t = upto;
    }
    if (t < end && t < inframes + 5) {
        upto = SDL_min(end, inframes + 5);
        SDL_memcpy(w, rpad + (t - inframes) * chans, (size_t)(upto - t) * chans * sizeof(float));
        w += (upto - t) * chans;
        t = upto;
    }
    SDL_memset(w, 0, ((size_t)(end - t) * chans + XBOX360AUDIO_SLACK_FLOATS) * sizeof(float));
    return window;
}

/* The ten taps of a mono output frame, from w on, times the coefficients:
   a vector that adds up to the output */
static __inline __vector4 XBOX360AUDIO_MonoTaps(const float *w, const float *c, __vector4 first_two)
{
    __vector4 a = __vmulfp(__lvx(c, 0), __loadunalignedvector(w));
    const __vector4 b = __vmulfp(__lvx(c, 16), __loadunalignedvector(w + 4));

    /* The last two of the third vector are past the taps */
    a = __vmaddfp(__lvx(c, 32), __vand(__loadunalignedvector(w + 8), first_two), a);
    return __vaddfp(a, b);
}

/* The ten taps of a stereo output frame, from w on, times the coefficients:
   a vector whose first and third add up to the left channel and second and
   fourth to the right */
static __inline __vector4 XBOX360AUDIO_StereoTaps(const float *w, const float *c)
{
    const __vector4 c0 = __lvx(c, 0), c1 = __lvx(c, 16), c2 = __lvx(c, 32);
    __vector4 a = __vmulfp(__vmrghw(c0, c0), __loadunalignedvector(w));
    __vector4 b = __vmulfp(__vmrglw(c0, c0), __loadunalignedvector(w + 4));

    a = __vmaddfp(__vmrghw(c1, c1), __loadunalignedvector(w + 8), a);
    b = __vmaddfp(__vmrglw(c1, c1), __loadunalignedvector(w + 12), b);
    a = __vmaddfp(__vmrghw(c2, c2), __loadunalignedvector(w + 16), a);
    return __vaddfp(a, b);
}

static void XBOX360AUDIO_Resample(int chans, int inrate, int outrate, const float *lpad, const float *rpad,
                                  const float *inbuf, int inframes, float *outbuf, int outframes)
{
    const Uint32 group = (chans == 1) ? 4 : (chans == 2) ? 2 : 1; /* output frames per vector */
    const Uint32 vecs = ((Uint32)chans + 3) / 4;
    const __vector4 first_two = __lvx(first_two_mask, 0);
    const __vector4 pick_lo = __lvx(pick_lo_bytes, 0);
    const __vector4 pick_hi = __lvx(pick_hi_bytes, 0);
    int i = 0;

    while (i < outframes) {
        const int s0 = (int)((Sint64)i * inrate / outrate);
        Uint32 n = XBOX360AUDIO_STAGED_FLOATS / (Uint32)chans;
        Uint32 whole, span, k, p;
        Uint32 r = 0; /* the first tap of the next output frame, in frames after s0 - 4 */
        const float *win;

        /* Output frames whose taps fit in the window. They're worked out a
           whole vector at a time, so a few more frames are loaded for the
           last. With no more than XBOX360AUDIO_MAX_STEP input frames per
           output frame, a vector's worth always fits. */
        if (n > (Uint32)(outframes - i)) {
            n = (Uint32)(outframes - i);
        }
        for (;;) {
            whole = (n + group - 1) & ~(group - 1);
            span = (Uint32)((Sint64)(i + (int)whole - 1) * inrate / outrate - s0) + XBOX360AUDIO_TAPS;
            if (span * (Uint32)chans <= XBOX360AUDIO_WINDOW_FLOATS || n == 1) {
                break;
            }
            n /= 2;
        }
        win = XBOX360AUDIO_LoadWindow(s0 - 4, span, chans, lpad, rpad, inbuf, inframes);

        p = (Uint32)i % phases;
        if (chans == 1) {
            float *o = staged;

            for (k = 0; k < whole; k += 4) {
                __vector4 t0, t1, t2, t3, a, b;

                t0 = XBOX360AUDIO_MonoTaps(win + r, coefs[p], first_two);
                r += steps[p];
                p = (p + 1 == phases) ? 0 : p + 1;
                t1 = XBOX360AUDIO_MonoTaps(win + r, coefs[p], first_two);
                r += steps[p];
                p = (p + 1 == phases) ? 0 : p + 1;
                t2 = XBOX360AUDIO_MonoTaps(win + r, coefs[p], first_two);
                r += steps[p];
                p = (p + 1 == phases) ? 0 : p + 1;
                t3 = XBOX360AUDIO_MonoTaps(win + r, coefs[p], first_two);
                r += steps[p];
                p = (p + 1 == phases) ? 0 : p + 1;

                /* Adding up across each: t0 to t3 become a vector of four */
                a = __vaddfp(__vmrghw(t0, t2), __vmrglw(t0, t2));
                b = __vaddfp(__vmrghw(t1, t3), __vmrglw(t1, t3));
                __stvx(__vaddfp(__vmrghw(a, b), __vmrglw(a, b)), o, 0);
                o += 4;
            }
        } else if (chans == 2) {
            float *o = staged;

            for (k = 0; k < whole; k += 2) {
                __vector4 t0, t1;

                t0 = XBOX360AUDIO_StereoTaps(win + 2 * r, coefs[p]);
                r += steps[p];
                p = (p + 1 == phases) ? 0 : p + 1;
                t1 = XBOX360AUDIO_StereoTaps(win + 2 * r, coefs[p]);
                r += steps[p];
                p = (p + 1 == phases) ? 0 : p + 1;

                /* Left and right of both */
                __stvx(__vaddfp(__vperm(t0, t1, pick_lo), __vperm(t0, t1, pick_hi)), o, 0);
                o += 4;
            }
        } else {
            /* Four channels per vector; the frames are written in order, so
               each overwrites what the last vector of the one before wrote
               past it */
            float *o = staged;

            for (k = 0; k < n; ++k) {
                const float *c = coefs[p];
                const __vector4 v0 = __lvx(c, 0), v1 = __lvx(c, 16), v2 = __lvx(c, 32);
                const __vector4 c0 = __vspltw(v0, 0), c1 = __vspltw(v0, 1), c2 = __vspltw(v0, 2), c3 = __vspltw(v0, 3);
                const __vector4 c4 = __vspltw(v1, 0), c5 = __vspltw(v1, 1), c6 = __vspltw(v1, 2), c7 = __vspltw(v1, 3);
                const __vector4 c8 = __vspltw(v2, 0), c9 = __vspltw(v2, 1);
                const float *w = win + r * (Uint32)chans;
                Uint32 v;

                for (v = 0; v < vecs; ++v) {
                    const float *x = w + 4 * v;
                    __vector4 a = __vmulfp(c0, __loadunalignedvector(x));
                    __vector4 b = __vmulfp(c1, __loadunalignedvector(x + chans));
                    a = __vmaddfp(c2, __loadunalignedvector(x + 2 * chans), a);
                    b = __vmaddfp(c3, __loadunalignedvector(x + 3 * chans), b);
                    a = __vmaddfp(c4, __loadunalignedvector(x + 4 * chans), a);
                    b = __vmaddfp(c5, __loadunalignedvector(x + 5 * chans), b);
                    a = __vmaddfp(c6, __loadunalignedvector(x + 6 * chans), a);
                    b = __vmaddfp(c7, __loadunalignedvector(x + 7 * chans), b);
                    a = __vmaddfp(c8, __loadunalignedvector(x + 8 * chans), a);
                    b = __vmaddfp(c9, __loadunalignedvector(x + 9 * chans), b);
                    __storeunalignedvector(__vaddfp(a, b), o + 4 * v);
                }
                o += chans;
                r += steps[p];
                p = (p + 1 == phases) ? 0 : p + 1;
            }
        }

        SDL_memcpy(outbuf + (size_t)i * chans, staged, (size_t)n * chans * sizeof(float));
        i += (int)n;
    }
}

SDL_bool SDL_PlatformResampleAudio(int chans, int inrate, int outrate,
                                   const float *lpadding, const float *rpadding, int paddinglen,
                                   const float *inbuf, int inframes, float *outbuf, int outframes)
{
    /* The filter uses five frames each side */
    if (outframes < XBOX360AUDIO_MIN_FRAMES || chans < 1 || chans > XBOX360AUDIO_MAX_CHANS ||
        inrate <= 0 || outrate <= 0 || paddinglen < 5 ||
        (Uint32)outrate / XBOX360AUDIO_Gcd((Uint32)inrate, (Uint32)outrate) > XBOX360AUDIO_MAX_PHASES ||
        (Uint64)inrate > (Uint64)outrate * XBOX360AUDIO_MAX_STEP || !XBOX360AUDIO_Enabled()) {
        return SDL_FALSE;
    }
    if (!SDL_AtomicTryLock(&resample_lock)) {
        return SDL_FALSE; /* another thread is resampling */
    }
    if (inrate != phase_inrate || outrate != phase_outrate) {
        XBOX360AUDIO_MakePhases(inrate, outrate);
    }
    XBOX360AUDIO_Resample(chans, inrate, outrate, lpadding + (paddinglen - 5) * chans, rpadding,
                          inbuf, inframes, outbuf, outframes);
    SDL_AtomicUnlock(&resample_lock);
    return SDL_TRUE;
}

/* Converting */

/* AUDIO_F32SYS to AUDIO_S16SYS in place, as SDL_Convert_F32_to_S16_Scalar() */
static void SDLCALL XBOX360AUDIO_Convert_F32_to_S16(SDL_AudioCVT *cvt, SDL_AudioFormat format)
{
    XBOX360_ConvertF32ToS16((short *)cvt->buf, (const float *)cvt->buf, cvt->len_cvt / (int)sizeof(float));

    cvt->len_cvt /= 2;
    if (cvt->filters[++cvt->filter_index]) {
        cvt->filters[cvt->filter_index](cvt, AUDIO_S16SYS);
    }
}

/* One sample as SDL_Convert_S16_to_F32_Scalar() does it: a float in
   [256, 258) made from the bits, less 257 */
static SDL_INLINE float XBOX360AUDIO_SampleS16ToF32(Sint16 sample)
{
    union
    {
        Uint32 u;
        float f;
    } x;

    x.u = (Uint16)sample ^ 0x43808000u;
    return x.f - 257.0f;
}

/* AUDIO_S16SYS to AUDIO_F32SYS in place, as SDL_Convert_S16_to_F32_Scalar():
   sample / 32768, which is exact in a float. The floats take twice the
   room, so it goes from the end backwards, and each block's samples are
   read before anything is written over them. */
static void SDLCALL XBOX360AUDIO_Convert_S16_to_F32(SDL_AudioCVT *cvt, SDL_AudioFormat format)
{
    const int count = cvt->len_cvt / (int)sizeof(Sint16);
    const Sint16 *src = (const Sint16 *)cvt->buf;
    float *dst = (float *)cvt->buf;
    int i = count - 1;

    if (XBOX360AUDIO_Enabled()) {
        for (; i >= 0 && ((i + 1) & 7); --i) {
            dst[i] = XBOX360AUDIO_SampleS16ToF32(src[i]);
        }
        for (i -= 7; i >= 0; i -= 8) {
            const __vector4 s = __loadunalignedvector(src + i);
            const __vector4 hi = __vcfsx(__vupkhsh(s), 15);
            const __vector4 lo = __vcfsx(__vupklsh(s), 15);

            __storeunalignedvector(lo, dst + i + 4);
            __storeunalignedvector(hi, dst + i);
        }
    } else {
        for (; i >= 0; --i) {
            dst[i] = XBOX360AUDIO_SampleS16ToF32(src[i]);
        }
    }

    cvt->len_cvt *= 2;
    if (cvt->filters[++cvt->filter_index]) {
        cvt->filters[cvt->filter_index](cvt, AUDIO_F32SYS);
    }
}

void SDL_PlatformChooseAudioConverters(void)
{
    SDL_Convert_F32_to_S16 = XBOX360AUDIO_Convert_F32_to_S16;
    SDL_Convert_S16_to_F32 = XBOX360AUDIO_Convert_S16_to_F32;
}

#endif /* SDL_AUDIO_DRIVER_XBOX360 && SDL_AUDIO_PLATFORM_ACCELERATION */

/* vi: set ts=4 sw=4 expandtab: */
