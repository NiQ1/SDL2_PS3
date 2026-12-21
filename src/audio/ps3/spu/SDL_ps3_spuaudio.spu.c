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

/* SPURS task that mixes, resamples and converts audio for SDL on the PS3.

   The task waits for a SPURS signal from the PPU, reads the job from main
   memory, does it, and reports back by writing the job's number into main
   memory. While it waits, SPURS can run other workloads on the SPU.

   Only the program, its coefficient table and the stack are saved when the
   task is switched out (CELL_SPU_LS_PARAM limits the heap and stack). The
   buffers for the data, which don't outlive a job, are in the volatile area
   between them, which isn't saved.

   - Mixing does what SDL_MixAudioFormat() does for AUDIO_S16MSB (with the
     same results) and AUDIO_F32MSB.
   - Converting does what SDL_Convert_F32_to_S16_Scalar() does (with the
     same results for samples from -384 to 384), in place, or what
     SDL_Convert_S16_to_F32_Scalar() does (with the same results), in place
     in a buffer that starts on a 16 byte boundary.
   - Resampling does what SDL_ResampleAudio() does, with the same filter.
     Its ten coefficients for an output frame only depend on where the frame
     falls between two input frames, which repeats every outrate / gcd(inrate,
     outrate) frames, so they're worked out once per pair of rates.
     The input is used as it is in memory. For mono and stereo, the ten
     frames an output frame needs are three or five vectors, multiplied by
     the coefficients and then added up across the vector, for four mono or
     two stereo output frames at a time; with more channels, each vector of
     four channels of the output is ten of the input times a coefficient.

   The buffers can start anywhere. DMA moves aligned 16 byte blocks, so the
   blocks around the data are read, and only the bytes of the destination
   are written back, in as many DMAs as their alignment needs.

   Built into SDL_spuaudio_ps3_compiled.h by build_spu.bat. */

#include <stdint.h>
#include <spu_intrinsics.h>
#include <spu_mfcio.h>
#include <stdlib.h>
#include <cell/spurs/task.h>
#include <cell/spurs/event_flag.h>

#include "../../SDL_audio_resampler_filter.h"

#define JOB_NOP      0
#define JOB_MIX      1
#define JOB_RESAMPLE 2
#define JOB_QUIT     3
#define JOB_CONVERT  4
#define JOB_CONVERT_S16 5

#define MAX_CHANNELS 8
#define TAPS         10 /* input frames s-4 to s+5 for an output frame after frame s */
#define MAX_PHASES   1024
#define MAX_STEP     64 /* input frames per output frame, as in SDL_ps3audio_spu.c */

#define MIX_PIECE     4096 /* bytes mixed at a time */
#define IN_BYTES      32768 /* input bytes per piece, with the taps around them */
#define RAW_BEFORE    (4 * MAX_CHANNELS * 4 + 16) /* room in raw[] for the left padding */
#define OUT_BYTES     8192 /* output bytes per piece */
#define CONVERT_PIECE 4096 /* samples converted at a time: 16 KB in raw, 8 KB in out */
#define CONVERT_S16_PIECE 2048 /* 16-bit samples converted at a time: 4 KB in raw, 8 KB in out */
#define DMA_MAX       16384

/* Must match SDL_ps3audio_spu.c */
typedef struct
{
    uint32_t job;
    uint32_t is_float;  /* mixing: AUDIO_F32MSB, not AUDIO_S16MSB */
    uint64_t src;       /* mixing: source; resampling: input */
    uint64_t dst;
    uint32_t len;       /* mixing: bytes; converting: samples */
    int32_t volume;
    uint64_t lpadding;  /* resampling: the 5 frames before the input */
    uint64_t rpadding;  /* resampling: the 5 frames after it */
    uint32_t chans;
    uint32_t inrate;
    uint32_t outrate;
    uint32_t inframes;
    uint32_t outframes;
    uint32_t number;    /* reported back when done */
    uint64_t wake;      /* event flag to set when done (the PPU sleeps), or 0 */
    uint32_t pad[12];
} AudioJob;

typedef struct
{
    uint32_t done; /* the number of the job last finished */
    uint32_t pad[31];
} AudioDone;

/* No heap; a 16 KB stack. The rest of the LS is the volatile area. */
CELL_SPU_LS_PARAM(0, 16 * 1024);

static AudioJob job __attribute__((aligned(128)));
static AudioDone done __attribute__((aligned(128)));

/* Kept between jobs: the resampling coefficients for the last rates, each
   phase's in three vectors (the last two are zero), and the number of input
   frames from each phase's output frame to the next */
static float coefs[MAX_PHASES][12] __attribute__((aligned(16)));
static uint32_t steps[MAX_PHASES];
static uint32_t phase_inrate, phase_outrate, phases;

/* Shuffle patterns: bytes 0-15 are from the first vector, 16-31 from the second */
static const vec_uchar16 iota = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };
static const vec_uchar16 pick_lo = { 0, 1, 2, 3, 4, 5, 6, 7, 16, 17, 18, 19, 20, 21, 22, 23 };    /* a0 a1 b0 b1 */
static const vec_uchar16 pick_hi = { 8, 9, 10, 11, 12, 13, 14, 15, 24, 25, 26, 27, 28, 29, 30, 31 }; /* a2 a3 b2 b3 */
static const vec_uchar16 pick_even = { 0, 1, 2, 3, 8, 9, 10, 11, 16, 17, 18, 19, 24, 25, 26, 27 }; /* a0 a2 b0 b2 */
static const vec_uchar16 pick_odd = { 4, 5, 6, 7, 12, 13, 14, 15, 20, 21, 22, 23, 28, 29, 30, 31 }; /* a1 a3 b1 b3 */
static const vec_uchar16 dup_lo = { 0, 1, 2, 3, 0, 1, 2, 3, 4, 5, 6, 7, 4, 5, 6, 7 };              /* a0 a0 a1 a1 */
static const vec_uchar16 dup_hi = { 8, 9, 10, 11, 8, 9, 10, 11, 12, 13, 14, 15, 12, 13, 14, 15 };  /* a2 a2 a3 a3 */
static const vec_uchar16 splat[4] = {
    { 0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3 },
    { 4, 5, 6, 7, 4, 5, 6, 7, 4, 5, 6, 7, 4, 5, 6, 7 },
    { 8, 9, 10, 11, 8, 9, 10, 11, 8, 9, 10, 11, 8, 9, 10, 11 },
    { 12, 13, 14, 15, 12, 13, 14, 15, 12, 13, 14, 15, 12, 13, 14, 15 }
};

/* Buffers for a job, in the volatile area */
typedef struct
{
    /* Mixing. The source has a spare block on each side, as it's read shifted. */
    uint8_t mix_src_buf[16 + MIX_PIECE + 32 + 16] __attribute__((aligned(128)));
    uint8_t mix_dst[MIX_PIECE + 32] __attribute__((aligned(128)));

    /* Resampling */
    uint8_t raw[RAW_BEFORE + 16 + IN_BYTES + 64] __attribute__((aligned(128)));
    uint8_t edge[2][TAPS * MAX_CHANNELS * 4 + 32] __attribute__((aligned(128)));
    uint8_t out[OUT_BYTES + 32] __attribute__((aligned(128)));
} Buffers;

static Buffers *buffers;
#define mix_src (buffers->mix_src_buf + 16)
#define mix_dst (buffers->mix_dst)
#define raw     (buffers->raw)
#define edge    (buffers->edge)
#define frames  (buffers->frames)
#define out     (buffers->out)

static void Wait(unsigned int tag)
{
    mfc_write_tag_mask(1 << tag);
    mfc_read_tag_status_all();
}

/* Reads the 16 byte blocks around size bytes at ea into ls, which is aligned.
   Returns where the bytes start in ls. */
static uint32_t GetAround(void *ls, uint64_t ea, uint32_t size, unsigned int tag)
{
    const uint64_t start = ea & ~15ULL;
    uint32_t total = (uint32_t)(((ea + size + 15) & ~15ULL) - start);
    uint32_t offset = 0;

    while (total > 0) {
        const uint32_t n = total < DMA_MAX ? total : DMA_MAX;
        mfc_get((uint8_t *)ls + offset, start + offset, n, tag, 0, 0);
        offset += n;
        total -= n;
    }
    return (uint32_t)(ea & 15);
}

/* Writes size bytes to ea from ls + (ea & 15), where ls is aligned. The size
   and ea are multiples of 2. */
static void PutExact(void *ls, uint64_t ea, uint32_t size, unsigned int tag)
{
    uint8_t *p = (uint8_t *)ls + (ea & 15);

    /* The head, up to the first aligned block */
    while (size > 0 && (ea & 15)) {
        uint32_t n = 2;
        if (!(ea & 7) && size >= 8) {
            n = 8;
        } else if (!(ea & 3) && size >= 4) {
            n = 4;
        }
        mfc_put(p, ea, n, tag, 0, 0);
        p += n;
        ea += n;
        size -= n;
    }
    /* Whole blocks */
    while (size >= 16) {
        uint32_t n = size & ~15U;
        if (n > DMA_MAX) {
            n = DMA_MAX;
        }
        mfc_put(p, ea, n, tag, 0, 0);
        p += n;
        ea += n;
        size -= n;
    }
    /* The tail */
    while (size > 0) {
        uint32_t n = 2;
        if (size >= 8) {
            n = 8;
        } else if (size >= 4) {
            n = 4;
        }
        mfc_put(p, ea, n, tag, 0, 0);
        p += n;
        ea += n;
        size -= n;
    }
}

/* Mixing */

/* (sample * volume) / 128 with C's rounding toward zero, as ADJUST_VOLUME() */
static vec_int4 ScaleS16(vec_int4 product)
{
    const vec_int4 round = spu_and(spu_rlmaska(product, -31), spu_splats(127));
    return spu_rlmaska(spu_add(product, round), -7);
}

static vec_int4 ClampS16(vec_int4 v)
{
    v = spu_sel(v, spu_splats(32767), spu_cmpgt(v, spu_splats(32767)));
    return spu_sel(v, spu_splats(-32768), spu_cmpgt(spu_splats(-32768), v));
}

static void Mix(void)
{
    const vec_uchar16 pack = { 2, 3, 18, 19, 6, 7, 22, 23, 10, 11, 26, 27, 14, 15, 30, 31 };
    const vec_short8 volume16 = spu_splats((short)job.volume);
    const vec_float4 volume = spu_splats((float)job.volume);
    const vec_float4 scale = spu_splats(1.0f / 128.0f);
    uint32_t offset;

    for (offset = 0; offset < job.len; offset += MIX_PIECE) {
        const uint32_t size = (job.len - offset < MIX_PIECE) ? job.len - offset : MIX_PIECE;
        const uint32_t src_at = GetAround(mix_src, job.src + offset, size, 0);
        const uint32_t dst_at = GetAround(mix_dst, job.dst + offset, size, 0);
        /* Destination block i lines up with the source bytes from
           16 * i + src_at - dst_at, which can start in the block before */
        const uint32_t shift = (src_at - dst_at) & 15;
        const vec_uchar16 rotate = (vec_uchar16)spu_add(spu_splats(shift * 0x01010101U),
                                                        ((vec_uint4){ 0x00010203, 0x04050607, 0x08090A0B, 0x0C0D0E0F }));
        const vec_float4 *s = (const vec_float4 *)mix_src - ((src_at < dst_at) ? 1 : 0);
        const uint32_t blocks = (dst_at + size + 15) / 16;
        uint32_t i;

        Wait(0);
        for (i = 0; i < blocks; ++i) {
            /* Bytes outside the data are mixed too, but never written back */
            const vec_float4 x = shift ? spu_shuffle(s[i], s[i + 1], rotate) : s[i];
            vec_float4 *d = (vec_float4 *)mix_dst + i;

            if (job.is_float) {
                *d = spu_add(spu_mul(spu_mul(x, volume), scale), *d);
            } else {
                const vec_short8 d16 = (vec_short8)*d;
                const vec_short8 s16 = (vec_short8)x;
                const vec_int4 even = ClampS16(spu_add(spu_rlmaska((vec_int4)d16, -16), ScaleS16(spu_mule(s16, volume16))));
                const vec_int4 odd = ClampS16(spu_add(spu_extend(d16), ScaleS16(spu_mulo(s16, volume16))));
                *d = (vec_float4)spu_shuffle(even, odd, pack);
            }
        }
        PutExact(mix_dst, job.dst + offset, size, 0);
        Wait(0);
    }
}

/* Converting */

/* Four floats to 16-bit samples: scaled by 32768, rounded to the nearest
   integer (halfway values to the even one) and clamped. SPU float arithmetic
   always rounds toward zero, so the rounding is done on the bits: a float
   is m * 2^(e - 150), with the 24-bit m, and m * 2^(e - 135) is the result
   before rounding. */
static vec_int4 ConvertF32ToS16(vec_float4 f)
{
    const vec_uint4 bits = (vec_uint4)f;
    const vec_uint4 m = spu_or(spu_and(bits, spu_splats(0x007FFFFFU)), spu_splats(0x00800000U));
    const vec_int4 e = (vec_int4)spu_and(spu_rlmask(bits, -23), spu_splats(0xFFU));
    vec_int4 shift = spu_sub(spu_splats(135), e);
    /* Shifts below 1 are 2^23 and more, which clamp; above 31 they're 0 */
    const vec_uint4 big = spu_cmpgt(spu_splats(1), shift);
    vec_uint4 q, rest, half, up, low, high;

    shift = spu_sel(shift, spu_splats(31), spu_cmpgt(shift, spu_splats(31)));
    shift = spu_sel(shift, spu_splats(1), big);
    q = spu_rlmask(m, spu_sub(spu_splats(0), shift));
    rest = spu_and(m, spu_sub(spu_sl(spu_splats(1U), (vec_uint4)shift), spu_splats(1U)));
    half = spu_sl(spu_splats(1U), (vec_uint4)spu_sub(shift, spu_splats(1)));
    up = spu_or(spu_cmpgt(rest, half), spu_and(spu_cmpeq(rest, half), spu_cmpeq(spu_and(q, spu_splats(1U)), spu_splats(1U))));
    q = spu_sub(q, up); /* up is ~0 (-1) where it rounds up */
    q = spu_sel(q, spu_splats(0x8000U), big);

    low = spu_sel(q, spu_splats(0x8000U), spu_cmpgt(q, spu_splats(0x8000U)));
    high = spu_sel(q, spu_splats(0x7FFFU), spu_cmpgt(q, spu_splats(0x7FFFU)));
    return spu_sel((vec_int4)high, spu_sub(spu_splats(0), (vec_int4)low), spu_cmpgt(spu_splats(0), (vec_int4)bits));
}

static void Convert(void)
{
    const vec_uchar16 pack = { 2, 3, 6, 7, 10, 11, 14, 15, 18, 19, 22, 23, 26, 27, 30, 31 };
    uint32_t offset;

    /* In place, each piece is written after it was read, and before the
       samples it's written over are read */
    for (offset = 0; offset < job.len; offset += CONVERT_PIECE) {
        const uint32_t count = (job.len - offset < CONVERT_PIECE) ? job.len - offset : CONVERT_PIECE;
        const uint64_t dst_ea = job.dst + (uint64_t)offset * 2;
        const uint32_t dst_at = (uint32_t)(dst_ea & 15);
        const uint32_t src_at = 32 + GetAround(raw + 32, job.src + (uint64_t)offset * 4, count * 4, 0);
        /* Output block i holds samples from (16 * i - dst_at) / 2, whose
           floats start at byte at + 32 * i of raw */
        const uint32_t at = src_at - 2 * dst_at;
        const uint32_t shift = at & 15;
        const vec_uchar16 rotate = (vec_uchar16)spu_add(spu_splats(shift * 0x01010101U),
                                                        ((vec_uint4){ 0x00010203, 0x04050607, 0x08090A0B, 0x0C0D0E0F }));
        const vec_float4 *s = (const vec_float4 *)(raw + (at & ~15U));
        const uint32_t blocks = (dst_at + count * 2 + 15) / 16;
        uint32_t i;

        Wait(0);
        for (i = 0; i < blocks; ++i) {
            /* Samples outside the data are converted too, but never written */
            const vec_float4 a = spu_shuffle(s[2 * i], s[2 * i + 1], rotate);
            const vec_float4 b = spu_shuffle(s[2 * i + 1], s[2 * i + 2], rotate);
            ((vec_int4 *)out)[i] = (vec_int4)spu_shuffle(ConvertF32ToS16(a), ConvertF32ToS16(b), pack);
        }
        PutExact(out, dst_ea, count * 2, 0);
        Wait(0);
    }
}

/* 16-bit samples to floats: sample / 32768, which is exact. The buffer
   starts on a 16 byte boundary, so the pieces, at multiples of
   CONVERT_S16_PIECE samples, do too, on both sides. */
static void ConvertS16(void)
{
    /* Four samples, each in the low half of a word, to be sign extended */
    const vec_uchar16 first = { 0x80, 0x80, 0, 1, 0x80, 0x80, 2, 3, 0x80, 0x80, 4, 5, 0x80, 0x80, 6, 7 };
    const vec_uchar16 second = { 0x80, 0x80, 8, 9, 0x80, 0x80, 10, 11, 0x80, 0x80, 12, 13, 0x80, 0x80, 14, 15 };
    uint32_t end = job.len;

    /* In place, the floats take twice the room, so the pieces go from the
       last to the first: each is read before anything is written over it,
       and what's written is never read again */
    while (end > 0) {
        const uint32_t start = (end - 1) & ~(uint32_t)(CONVERT_S16_PIECE - 1);
        const uint32_t count = end - start;
        const uint32_t blocks = (count + 7) / 8;
        const vec_short8 *s = (const vec_short8 *)raw;
        vec_float4 *f = (vec_float4 *)out;
        uint32_t i;

        GetAround(raw, job.src + (uint64_t)start * 2, count * 2, 0);
        Wait(0);
        for (i = 0; i < blocks; ++i) {
            /* Samples after the data are converted too, but never written */
            f[2 * i] = spu_convtf(spu_extend((vec_short8)spu_shuffle(s[i], s[i], first)), 15);
            f[2 * i + 1] = spu_convtf(spu_extend((vec_short8)spu_shuffle(s[i], s[i], second)), 15);
        }
        PutExact(out, job.dst + (uint64_t)start * 4, count * 4, 0);
        Wait(0);
        end = start;
    }
}

/* Resampling */

static uint32_t Gcd(uint32_t a, uint32_t b)
{
    while (b) {
        const uint32_t t = a % b;
        a = b;
        b = t;
    }
    return a;
}

/* The coefficients of input frames s-4 to s+5 for each phase, the same as
   SDL_ResampleAudio() uses for its left and right wings */
static void MakePhases(void)
{
    const uint32_t inrate = job.inrate, outrate = job.outrate;
    uint32_t p, fraction = 0;
    int j;

    phases = outrate / Gcd(inrate, outrate);
    for (p = 0; p < phases; ++p) {
        const int index1 = (int)(fraction * RESAMPLER_SAMPLES_PER_ZERO_CROSSING / outrate);
        const int index2 = (int)((outrate - fraction) * RESAMPLER_SAMPLES_PER_ZERO_CROSSING / outrate);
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
        steps[p] = (uint32_t)(((uint64_t)fraction + inrate) / outrate);
        fraction = (uint32_t)(((uint64_t)fraction + inrate) % outrate);
    }
    phase_inrate = inrate;
    phase_outrate = outrate;
}

/* A shuffle pattern for the 16 bytes from offset bytes into the first of
   two vectors */
static inline vec_uchar16 BytesFrom(uint32_t offset)
{
    /* Bytes add without carries, as none passes 31 */
    return (vec_uchar16)spu_add((vec_uint4)iota, (vec_uint4)spu_splats((unsigned char)offset));
}

/* The four floats from x, which is 4 byte aligned, with m = BytesFrom() of
   its offset in its block */
static inline vec_float4 Load4(const float *x, vec_uchar16 m)
{
    const vec_float4 *q = (const vec_float4 *)((uintptr_t)x & ~(uintptr_t)15);
    return spu_shuffle(q[0], q[1], m);
}

/* Stores four floats at d, which is 4 byte aligned */
static inline void Store4(float *d, vec_float4 v)
{
    vec_float4 *q = (vec_float4 *)((uintptr_t)d & ~(uintptr_t)15);
    const uint32_t offset = (uint32_t)(uintptr_t)d & 15;
    const vec_float4 moved = spu_rlqwbyte(v, 16 - offset);  /* v's first byte at offset */
    const vec_uint4 mine = spu_rlmaskqwbyte(spu_splats(0xFFFFFFFFU), -(int)offset); /* bytes offset to 15 */

    q[0] = spu_sel(q[0], moved, mine);
    q[1] = spu_sel(moved, q[1], mine);
}

/* Puts frames first to first + count - 1 of the input, where frames before
   the input come from the left padding, the five after it from the right
   padding and any after those are silent, one after another in raw[] as
   they are in the input. Returns where frame first is. */
static const float *LoadWindow(int32_t first, uint32_t count, const float *lpad, const float *rpad)
{
    const uint32_t chans = job.chans;
    const int32_t inframes = (int32_t)job.inframes;
    const int32_t last = first + (int32_t)count - 1;
    const int32_t in_first = first < 0 ? 0 : first;
    const int32_t in_last = last < inframes - 1 ? last : inframes - 1;
    float *win = (float *)(raw + RAW_BEFORE);
    int32_t t;
    uint32_t c;

    if (in_last >= in_first) {
        const uint32_t at = GetAround(raw + RAW_BEFORE, job.src + (uint64_t)in_first * chans * 4, (uint32_t)(in_last - in_first + 1) * chans * 4, 0);
        win = (float *)(raw + RAW_BEFORE + at) - (in_first - first) * (int32_t)chans;
        Wait(0); /* the padding goes in the blocks around the input */
    }
    for (t = first; t < 0 && t <= last; ++t) {
        for (c = 0; c < chans; ++c) {
            win[(t - first) * (int32_t)chans + (int32_t)c] = lpad[(t + 5) * (int32_t)chans + (int32_t)c];
        }
    }
    for (t = (first > inframes ? first : inframes); t <= last; ++t) {
        for (c = 0; c < chans; ++c) {
            win[(t - first) * (int32_t)chans + (int32_t)c] = (t - inframes < 5) ? rpad[(t - inframes) * (int32_t)chans + (int32_t)c] : 0.0f;
        }
    }
    return win;
}

/* The ten taps of a mono output frame, from w on, times the coefficients:
   a vector that adds up to the output */
static inline vec_float4 MonoTaps(const float *w, const vec_float4 *c)
{
    const vec_float4 *q = (const vec_float4 *)((uintptr_t)w & ~(uintptr_t)15);
    const vec_uchar16 m = BytesFrom((uint32_t)(uintptr_t)w & 15);
    /* The last two of the third vector are past the taps, and their
       coefficients zero (and SPU floats have no NaN or infinity, so that
       gives zero whatever is there) */
    vec_float4 a = spu_mul(c[0], spu_shuffle(q[0], q[1], m));
    const vec_float4 b = spu_mul(c[1], spu_shuffle(q[1], q[2], m));
    a = spu_madd(c[2], spu_shuffle(q[2], q[3], m), a);
    return spu_add(a, b);
}

/* The ten taps of a stereo output frame, from w on, times the
   coefficients: a vector whose first and third add up to the left
   channel and second and fourth to the right */
static inline vec_float4 StereoTaps(const float *w, const vec_float4 *c)
{
    const vec_float4 *q = (const vec_float4 *)((uintptr_t)w & ~(uintptr_t)15);
    const vec_uchar16 m = BytesFrom((uint32_t)(uintptr_t)w & 15);
    vec_float4 a = spu_mul(spu_shuffle(c[0], c[0], dup_lo), spu_shuffle(q[0], q[1], m));
    vec_float4 b = spu_mul(spu_shuffle(c[0], c[0], dup_hi), spu_shuffle(q[1], q[2], m));
    a = spu_madd(spu_shuffle(c[1], c[1], dup_lo), spu_shuffle(q[2], q[3], m), a);
    b = spu_madd(spu_shuffle(c[1], c[1], dup_hi), spu_shuffle(q[3], q[4], m), b);
    a = spu_madd(spu_shuffle(c[2], c[2], dup_lo), spu_shuffle(q[4], q[5], m), a);
    return spu_add(a, b);
}

static void Resample(void)
{
    const uint32_t chans = job.chans, inrate = job.inrate, outrate = job.outrate;
    const uint32_t vecs = (chans + 3) / 4;
    const uint32_t frame_bytes = chans * 4;
    const uint32_t group = (chans == 1) ? 4 : (chans == 2) ? 2 : 1; /* output frames per vector */
    const uint32_t lpad_at = GetAround(edge[0], job.lpadding, 5 * frame_bytes, 1);
    const uint32_t rpad_at = GetAround(edge[1], job.rpadding, 5 * frame_bytes, 1);
    const float *lpad = (const float *)(edge[0] + lpad_at);
    const float *rpad = (const float *)(edge[1] + rpad_at);
    uint32_t i = 0;

    if (inrate != phase_inrate || outrate != phase_outrate) {
        MakePhases();
    }
    Wait(1);

    while (i < job.outframes) {
        const int32_t s0 = (int32_t)((uint64_t)i * inrate / outrate);
        const uint32_t out_at = (uint32_t)((job.dst + (uint64_t)i * frame_bytes) & 15);
        uint32_t n = (OUT_BYTES - 16) / frame_bytes;
        uint32_t whole, span, k, p;
        uint32_t r = 0; /* the first tap of the next output frame, in frames after s0 - 4 */
        const float *win;

        /* Output frames whose taps fit in raw[]. They're worked out a whole
           vector at a time, so a few more frames are loaded for the last.
           With no more than MAX_STEP input frames per output frame, a vector's
           worth always fits. */
        if (n > job.outframes - i) {
            n = job.outframes - i;
        }
        for (;;) {
            whole = (n + group - 1) & ~(group - 1);
            span = (uint32_t)((uint64_t)(i + whole - 1) * inrate / outrate - (uint64_t)s0) + TAPS;
            if (span * frame_bytes <= IN_BYTES || n == 1) {
                break;
            }
            n /= 2;
        }
        win = LoadWindow(s0 - 4, span, lpad, rpad);

        /* Into out[] from its start; moved along after */
        p = (uint32_t)(i % phases);
        if (chans == 1) {
            vec_float4 *o = (vec_float4 *)out;

            for (k = 0; k < whole; k += 4) {
                vec_float4 t0, t1, t2, t3, a, b;

                t0 = MonoTaps(win + r, (const vec_float4 *)coefs[p]);
                r += steps[p];
                p = (p + 1 == phases) ? 0 : p + 1;
                t1 = MonoTaps(win + r, (const vec_float4 *)coefs[p]);
                r += steps[p];
                p = (p + 1 == phases) ? 0 : p + 1;
                t2 = MonoTaps(win + r, (const vec_float4 *)coefs[p]);
                r += steps[p];
                p = (p + 1 == phases) ? 0 : p + 1;
                t3 = MonoTaps(win + r, (const vec_float4 *)coefs[p]);
                r += steps[p];
                p = (p + 1 == phases) ? 0 : p + 1;

                /* Adding up across each: t0 to t3 become a vector of four */
                a = spu_add(spu_shuffle(t0, t1, pick_lo), spu_shuffle(t0, t1, pick_hi));
                b = spu_add(spu_shuffle(t2, t3, pick_lo), spu_shuffle(t2, t3, pick_hi));
                *o++ = spu_add(spu_shuffle(a, b, pick_even), spu_shuffle(a, b, pick_odd));
            }
        } else if (chans == 2) {
            vec_float4 *o = (vec_float4 *)out;

            for (k = 0; k < whole; k += 2) {
                vec_float4 t0, t1;

                t0 = StereoTaps(win + 2 * r, (const vec_float4 *)coefs[p]);
                r += steps[p];
                p = (p + 1 == phases) ? 0 : p + 1;
                t1 = StereoTaps(win + 2 * r, (const vec_float4 *)coefs[p]);
                r += steps[p];
                p = (p + 1 == phases) ? 0 : p + 1;

                /* Left and right of both */
                *o++ = spu_add(spu_shuffle(t0, t1, pick_lo), spu_shuffle(t0, t1, pick_hi));
            }
        } else {
            /* Four channels per vector; the frames are written in order, so
               each overwrites what the last vector of the one before wrote
               past it */
            float *o = (float *)out;

            for (k = 0; k < n; ++k) {
                const vec_float4 *c = (const vec_float4 *)coefs[p];
                const vec_float4 c0 = spu_shuffle(c[0], c[0], splat[0]), c1 = spu_shuffle(c[0], c[0], splat[1]);
                const vec_float4 c2 = spu_shuffle(c[0], c[0], splat[2]), c3 = spu_shuffle(c[0], c[0], splat[3]);
                const vec_float4 c4 = spu_shuffle(c[1], c[1], splat[0]), c5 = spu_shuffle(c[1], c[1], splat[1]);
                const vec_float4 c6 = spu_shuffle(c[1], c[1], splat[2]), c7 = spu_shuffle(c[1], c[1], splat[3]);
                const vec_float4 c8 = spu_shuffle(c[2], c[2], splat[0]), c9 = spu_shuffle(c[2], c[2], splat[1]);
                const float *w = win + r * chans;
                /* Four frames are a whole number of blocks, so the taps'
                   offsets in their blocks repeat every four */
                const uint32_t at = (uint32_t)(uintptr_t)w;
                const vec_uchar16 m0 = BytesFrom(at & 15), m1 = BytesFrom((at + frame_bytes) & 15);
                const vec_uchar16 m2 = BytesFrom((at + 2 * frame_bytes) & 15), m3 = BytesFrom((at + 3 * frame_bytes) & 15);
                uint32_t v;

                for (v = 0; v < vecs; ++v) {
                    const float *x = w + 4 * v;
                    vec_float4 a = spu_mul(c0, Load4(x, m0));
                    vec_float4 b = spu_mul(c1, Load4(x + chans, m1));
                    a = spu_madd(c2, Load4(x + 2 * chans, m2), a);
                    b = spu_madd(c3, Load4(x + 3 * chans, m3), b);
                    a = spu_madd(c4, Load4(x + 4 * chans, m0), a);
                    b = spu_madd(c5, Load4(x + 5 * chans, m1), b);
                    a = spu_madd(c6, Load4(x + 6 * chans, m2), a);
                    b = spu_madd(c7, Load4(x + 7 * chans, m3), b);
                    a = spu_madd(c8, Load4(x + 8 * chans, m0), a);
                    b = spu_madd(c9, Load4(x + 9 * chans, m1), b);
                    Store4(o + 4 * v, spu_add(a, b));
                }
                o += chans;
                r += steps[p];
                p = (p + 1 == phases) ? 0 : p + 1;
            }
        }

        /* Moved along to where the destination starts in its block */
        if (out_at) {
            const vec_uchar16 m = BytesFrom(16 - out_at);
            vec_float4 *v = (vec_float4 *)out;
            uint32_t j = (out_at + n * frame_bytes + 15) / 16;

            while (--j > 0) {
                v[j] = spu_shuffle(v[j - 1], v[j], m);
            }
            v[0] = spu_shuffle(v[0], v[0], m); /* the bytes before out_at aren't written */
        }
        PutExact(out, job.dst + (uint64_t)i * frame_bytes, n * frame_bytes, 0);
        Wait(0);
        i += n;
    }
}

int cellSpursTaskMain(qword argTask, uint64_t argTaskset)
{
    const uint64_t job_ea = spu_extract((vec_ullong2)argTask, 0);
    const uint64_t done_ea = spu_extract((vec_ullong2)argTask, 1);
    void *area;
    uint32_t size;

    (void)argTaskset;
    if (cellSpursGetTaskVolatileArea(&area, &size) != CELL_OK ||
        size < sizeof(Buffers) + 128) {
        return 1; /* the PPU sees no answer and does the work itself */
    }
    buffers = (Buffers *)(((uintptr_t)area + 127) & ~(uintptr_t)127);

    for (;;) {
        cellSpursWaitSignal();
        mfc_get(&job, job_ea, sizeof(job), 0, 0, 0);
        Wait(0);
        if (job.job == JOB_QUIT) {
            break;
        } else if (job.job == JOB_MIX) {
            Mix();
        } else if (job.job == JOB_RESAMPLE) {
            Resample();
        } else if (job.job == JOB_CONVERT) {
            Convert();
        } else if (job.job == JOB_CONVERT_S16) {
            ConvertS16();
        }
        done.done = job.number;
        mfc_put(&done, done_ea, sizeof(done), 0, 0, 0);
        Wait(0);
        if (job.wake) {
            cellSpursEventFlagSet(job.wake, 1);
        }
    }
    return 0;
}
