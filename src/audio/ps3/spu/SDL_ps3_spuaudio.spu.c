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
     same results for samples from -384 to 384), in place.
   - Resampling does what SDL_ResampleAudio() does, with the same filter.
     Its ten coefficients for an output frame only depend on where the frame
     falls between two input frames, which repeats every outrate / gcd(inrate,
     outrate) frames, so they're worked out once per pair of rates.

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

#define MAX_CHANNELS 8
#define TAPS         10 /* input frames s-4 to s+5 for an output frame after frame s */
#define MAX_PHASES   1024

#define MIX_PIECE     4096 /* bytes mixed at a time */
#define IN_FRAMES     1024 /* input frames per piece, without the taps around them */
#define IN_BYTES      (IN_FRAMES * MAX_CHANNELS * 4)
#define OUT_BYTES     8192 /* output bytes per piece */
#define CONVERT_PIECE 4096 /* samples converted at a time: 16 KB in raw, 8 KB in out */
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

/* Kept between jobs: the resampling coefficients for the last rates */
static float coefs[MAX_PHASES][TAPS] __attribute__((aligned(16)));
static uint32_t phase_inrate, phase_outrate, phases;

/* Buffers for a job, in the volatile area */
typedef struct
{
    /* Mixing. The source has a spare block on each side, as it's read shifted. */
    uint8_t mix_src_buf[16 + MIX_PIECE + 32 + 16] __attribute__((aligned(128)));
    uint8_t mix_dst[MIX_PIECE + 32] __attribute__((aligned(128)));

    /* Resampling */
    uint8_t raw[IN_BYTES + TAPS * MAX_CHANNELS * 4 + 64] __attribute__((aligned(128)));
    uint8_t edge[2][TAPS * MAX_CHANNELS * 4 + 32] __attribute__((aligned(128)));
    vec_float4 frames[(IN_FRAMES + TAPS) * 2]; /* each frame in 1 or 2 vectors */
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
        fraction = (uint32_t)(((uint64_t)fraction + inrate) % outrate);
    }
    phase_inrate = inrate;
    phase_outrate = outrate;
}

/* Puts frames first to first + count - 1 of the input, where frames before
   the input come from the left padding and frames after it from the right
   padding, into frames[], one or two vectors each */
static void LoadFrames(int32_t first, uint32_t count, const float *lpad, const float *rpad)
{
    const uint32_t chans = job.chans;
    const uint32_t vecs = (chans + 3) / 4;
    const int32_t inframes = (int32_t)job.inframes;
    const int32_t in_first = first < 0 ? 0 : first;
    const int32_t in_last = (first + (int32_t)count - 1 < inframes - 1) ? first + (int32_t)count - 1 : inframes - 1;
    const float *in = (const float *)raw;
    uint32_t i, c;

    if (in_last >= in_first) {
        const uint32_t at = GetAround(raw, job.src + (uint64_t)in_first * chans * 4, (uint32_t)(in_last - in_first + 1) * chans * 4, 0);
        in = (const float *)(raw + at);
        Wait(0);
    }
    for (i = 0; i < count; ++i) {
        const int32_t t = first + (int32_t)i;
        const float *f;
        float *v = (float *)&frames[i * vecs];

        if (t < 0) {
            f = lpad + (t + 5) * (int32_t)chans;
        } else if (t >= inframes) {
            f = rpad + (t - inframes) * (int32_t)chans;
        } else {
            f = in + (t - in_first) * (int32_t)chans;
        }
        if (chans == 2) {
            v[0] = f[0];
            v[1] = f[1];
        } else {
            for (c = 0; c < chans; ++c) {
                v[c] = f[c];
            }
        }
    }
}

static void Resample(void)
{
    const uint32_t chans = job.chans, inrate = job.inrate, outrate = job.outrate;
    const uint32_t vecs = (chans + 3) / 4;
    const uint32_t frame_bytes = chans * 4;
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
        /* Output frames whose taps fit in frames[] and whose bytes fit in out[] */
        const int32_t s0 = (int32_t)((uint64_t)i * inrate / outrate);
        const uint32_t out_at = (uint32_t)((job.dst + (uint64_t)i * frame_bytes) & 15);
        uint32_t n = (OUT_BYTES - 16) / frame_bytes;
        uint32_t k, p, fraction;
        int32_t s;
        float *o;

        if (n > job.outframes - i) {
            n = job.outframes - i;
        }
        while ((uint32_t)((uint64_t)(i + n - 1) * inrate / outrate - (uint64_t)s0) + TAPS > IN_FRAMES + TAPS - 1) {
            n /= 2;
        }
        LoadFrames(s0 - 4, (uint32_t)((uint64_t)(i + n - 1) * inrate / outrate - (uint64_t)s0) + TAPS, lpad, rpad);

        s = s0;
        fraction = (uint32_t)((uint64_t)i * inrate % outrate);
        p = (uint32_t)(i % phases);
        o = (float *)(out + out_at);
        for (k = 0; k < n; ++k) {
            const vec_float4 *x = &frames[(uint32_t)(s - s0) * vecs];
            const float *c = coefs[p];
            uint32_t v;

            for (v = 0; v < vecs; ++v) {
                const vec_float4 *xv = x + v;
                vec_float4 a = spu_mul(xv[0], spu_splats(c[0]));
                vec_float4 b = spu_mul(xv[vecs], spu_splats(c[1]));
                a = spu_madd(xv[2 * vecs], spu_splats(c[2]), a);
                b = spu_madd(xv[3 * vecs], spu_splats(c[3]), b);
                a = spu_madd(xv[4 * vecs], spu_splats(c[4]), a);
                b = spu_madd(xv[5 * vecs], spu_splats(c[5]), b);
                a = spu_madd(xv[6 * vecs], spu_splats(c[6]), a);
                b = spu_madd(xv[7 * vecs], spu_splats(c[7]), b);
                a = spu_madd(xv[8 * vecs], spu_splats(c[8]), a);
                b = spu_madd(xv[9 * vecs], spu_splats(c[9]), b);
                a = spu_add(a, b);
                if (chans == 2) {
                    o[0] = spu_extract(a, 0);
                    o[1] = spu_extract(a, 1);
                } else {
                    const uint32_t left = chans - v * 4;
                    uint32_t c4;
                    for (c4 = 0; c4 < 4 && c4 < left; ++c4) {
                        o[v * 4 + c4] = spu_extract(a, (int)c4);
                    }
                }
            }
            o += chans;

            fraction += inrate;
            while (fraction >= outrate) {
                fraction -= outrate;
                ++s;
            }
            if (++p == phases) {
                p = 0;
            }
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
