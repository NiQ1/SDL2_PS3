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

#if SDL_VIDEO_RENDER_PS3

/* Each row is converted in chunks small enough to stay in the cache:
   decoded to ARGB8888 (A in the high byte) and encoded to the destination
   format. VMX works on 16 aligned bytes at a time, so chunks of unaligned
   rows, and the last of each row, go through aligned buffers.

   - Formats whose channels are all whole bytes (24 and 32 bit) are
     rearranged with vec_perm.
   - Packed 8 and 16 bit formats are worked on eight pixels at a time in 16
     bit lanes, every channel the same way, so without branches. A channel
     of b bits is widened by repeating its bits, as SDL's SDL_expand_byte
     tables do; that's (v * M) >> S, like (v * 33) >> 2 for 5 bits. It's
     narrowed by dropping the low bits, as SDL's blitters do.
   - ARGB2101010 has code of its own, matching SDL's macros for it.

   The results are SDL_ConvertPixels()'s, with two exceptions found on the
   devkit. SDL's blitters don't agree on the padding byte of 32 bit formats
   without alpha (some write 0, some 0xFF, some the source's alpha, and some
   leave the destination's byte as it was), so when it matters (pixels read
   back for the game), SDL_ConvertPixels() is asked once for each pair of
   formats with such a destination (PS3_GetPadding()). Keeping the
   destination's byte means reading it first, which makes those pairs
   slower. Textures don't need it: the RSX reads those formats as opaque. And SDL_ConvertPixels() to RGB332 is
   broken (it writes the same or no value for every pixel), so RGB332 gets
   what SDL_MapRGB() gives instead. */

#include "SDL_pixels.h"
#include "SDL_surface.h"
#include "SDL_atomic.h"
#include "SDL_PS3convert.h"

#include <altivec.h>

typedef vector unsigned int PS3_VU32;
typedef vector unsigned short PS3_VU16;
typedef vector unsigned char PS3_VU8;

#define PS3_CHUNK 256 /* pixels; a multiple of 16 */

/* A, R, G, B */
#define PS3_CHANNELS 4

typedef enum
{
    PS3_KIND_BYTES,  /* 24 and 32 bit, every channel a whole byte */
    PS3_KIND_PACKED, /* 8 and 16 bit */
    PS3_KIND_WIDE    /* ARGB2101010 */
} PS3_Kind;

/* What the padding byte of a 32 bit destination without alpha gets */
typedef enum
{
    PS3_PAD_ZERO,
    PS3_PAD_ONES,
    PS3_PAD_ALPHA, /* the source's alpha, 0xFF if it has none */
    PS3_PAD_RAW,   /* the source's own padding byte */
    PS3_PAD_KEEP,  /* left as it was in the destination */
    PS3_PAD_SDL    /* something else: SDL_ConvertPixels() does that pair */
} PS3_Padding;

typedef struct
{
    Uint32 format;
    PS3_Kind kind;
    int bpp;                 /* 1 to 4 */
    int shift[PS3_CHANNELS]; /* of each channel's lowest bit */
    int bits[PS3_CHANNELS];  /* 0 if there's no such channel */
    int pad_byte;            /* bytes formats: the byte without a channel, or -1 */
} PS3_Layout;

/* What decoding or encoding one format takes, worked out once per call */
typedef struct
{
    PS3_Layout layout;
    PS3_VU8 perm[4];               /* bytes; packed encoding: [0] A and R, [1] G and B */
    PS3_VU8 pad;                   /* bytes encoding: the padding byte */
    PS3_VU32 fill;                 /* bytes decoding: alpha of formats without it */
    PS3_VU16 shift[PS3_CHANNELS];  /* packed: where the channel is in the pixel */
    PS3_VU16 mask[PS3_CHANNELS];   /* packed decoding */
    PS3_VU16 mul[PS3_CHANNELS];    /* packed decoding: (v * mul) >> post repeats the bits */
    PS3_VU16 post[PS3_CHANNELS];
    PS3_VU16 fill16[PS3_CHANNELS]; /* packed decoding: 0xFF for a missing alpha */
    PS3_VU16 cut[PS3_CHANNELS];    /* packed encoding: low bits dropped, 8 for no channel */
    SDL_bool keep;                 /* bytes encoding: the padding byte stays as it is in 'out' */
} PS3_Coder;

static int PS3_LowestBit(Uint32 mask)
{
    int shift = 0;
    while (mask && !(mask & 1)) {
        mask >>= 1;
        ++shift;
    }
    return shift;
}

static int PS3_CountBits(Uint32 mask)
{
    int bits = 0;
    while (mask) {
        bits += (int)(mask & 1);
        mask >>= 1;
    }
    return bits;
}

static SDL_bool PS3_GetLayout(Uint32 format, PS3_Layout *layout)
{
    Uint32 masks[PS3_CHANNELS];
    int bpp, i;
    SDL_bool bytes;

    if (SDL_ISPIXELFORMAT_FOURCC(format) || SDL_ISPIXELFORMAT_INDEXED(format) ||
        SDL_BYTESPERPIXEL(format) < 1 || SDL_BYTESPERPIXEL(format) > 4) {
        return SDL_FALSE;
    }
    if (!SDL_PixelFormatEnumToMasks(format, &bpp, &masks[1], &masks[2], &masks[3], &masks[0])) {
        return SDL_FALSE;
    }
    if (!masks[1] || !masks[2] || !masks[3]) {
        return SDL_FALSE;
    }
    layout->format = format;
    layout->bpp = SDL_BYTESPERPIXEL(format);
    bytes = (layout->bpp >= 3) ? SDL_TRUE : SDL_FALSE;
    for (i = 0; i < PS3_CHANNELS; ++i) {
        layout->shift[i] = PS3_LowestBit(masks[i]);
        layout->bits[i] = PS3_CountBits(masks[i]);
        if (layout->bits[i] && (layout->bits[i] != 8 || (layout->shift[i] & 7))) {
            bytes = SDL_FALSE;
        }
    }
    layout->pad_byte = -1;
    if (bytes) {
        layout->kind = PS3_KIND_BYTES;
        if (layout->bpp == 4 && !layout->bits[0]) {
            int used = 0;
            for (i = 1; i < PS3_CHANNELS; ++i) {
                used |= 1 << (3 - layout->shift[i] / 8);
            }
            for (i = 0; i < 4; ++i) {
                if (!(used & (1 << i))) {
                    layout->pad_byte = i;
                }
            }
        }
    } else if (layout->bpp <= 2) {
        layout->kind = PS3_KIND_PACKED;
    } else if (format == SDL_PIXELFORMAT_ARGB2101010) {
        layout->kind = PS3_KIND_WIDE;
    } else {
        return SDL_FALSE;
    }
    return SDL_TRUE;
}

SDL_bool PS3_CanConvertFormat(Uint32 format)
{
    PS3_Layout layout;
    return PS3_GetLayout(format, &layout);
}

static PS3_VU16 PS3_Splat16(Uint32 value)
{
    union
    {
        Uint16 u[8];
        PS3_VU16 v;
    } x;
    int i;
    for (i = 0; i < 8; ++i) {
        x.u[i] = (Uint16)value;
    }
    return x.v;
}

static PS3_VU32 PS3_Splat32(Uint32 value)
{
    union
    {
        Uint32 u[4];
        PS3_VU32 v;
    } x;
    x.u[0] = x.u[1] = x.u[2] = x.u[3] = value;
    return x.v;
}

static PS3_VU8 PS3_Pattern(const Uint8 *bytes)
{
    union
    {
        Uint8 u[16];
        PS3_VU8 v;
    } x;
    SDL_memcpy(x.u, bytes, 16);
    return x.v;
}

/* The byte of a pixel holding the channel, counted from the pixel's first
   byte in memory (the PS3 is big-endian) */
static int PS3_ByteOf(const PS3_Layout *layout, int channel)
{
    return layout->bpp - 1 - layout->shift[channel] / 8;
}

/* raw_pad: the source's padding byte goes in alpha, for PS3_PAD_RAW */
static void PS3_SetupDecoder(PS3_Coder *coder, const PS3_Layout *layout, SDL_bool raw_pad)
{
    int c, j, k;

    coder->layout = *layout;

    if (layout->kind == PS3_KIND_BYTES) {
        coder->fill = PS3_Splat32((layout->bits[0] || raw_pad) ? 0 : 0xFF000000u);
        for (k = 0; k < 4; ++k) {
            Uint8 pattern[16];
            /* 24 bit: output vector k starts at byte 12k, inside the pair of input vectors from 'first' */
            const int first = (layout->bpp == 3) ? ((k == 3) ? 2 : (12 * k) / 16) : k;
            const int start = (layout->bpp == 3) ? 12 * k - 16 * first : 0;
            for (j = 0; j < 4; ++j) {
                for (c = 0; c < PS3_CHANNELS; ++c) {
                    int byte = 0; /* a missing alpha is filled in */
                    if (layout->bits[c]) {
                        byte = PS3_ByteOf(layout, c);
                    } else if (raw_pad && layout->pad_byte >= 0) {
                        byte = layout->pad_byte;
                    }
                    pattern[4 * j + c] = (Uint8)(start + layout->bpp * j + byte);
                }
            }
            coder->perm[k] = PS3_Pattern(pattern);
        }
    } else if (layout->kind == PS3_KIND_PACKED) {
        /* Repeating b bits to make 8 is (v * mul) >> post */
        static const Uint16 muls[9] = { 0, 255, 85, 73, 17, 33, 65, 129, 1 };
        static const Uint16 posts[9] = { 0, 0, 0, 1, 0, 2, 4, 6, 0 };
        for (c = 0; c < PS3_CHANNELS; ++c) {
            const int bits = layout->bits[c];
            coder->shift[c] = PS3_Splat16((Uint32)layout->shift[c]);
            coder->mask[c] = PS3_Splat16(bits ? (1u << bits) - 1 : 0);
            coder->mul[c] = PS3_Splat16(muls[bits]);
            coder->post[c] = PS3_Splat16(posts[bits]);
            coder->fill16[c] = PS3_Splat16(bits ? 0 : 0xFF);
        }
    }
}

static void PS3_SetupEncoder(PS3_Coder *coder, const PS3_Layout *layout, PS3_Padding padding)
{
    int c, j, k;

    coder->layout = *layout;

    if (layout->kind == PS3_KIND_BYTES) {
        if (layout->bpp == 4) {
            Uint8 pattern[16];
            /* Pattern bytes from 16 come from the padding vector */
            for (j = 0; j < 4; ++j) {
                for (k = 0; k < 4; ++k) {
                    pattern[4 * j + k] = 16;
                }
                for (c = 0; c < PS3_CHANNELS; ++c) {
                    if (layout->bits[c]) {
                        pattern[4 * j + PS3_ByteOf(layout, c)] = (Uint8)(4 * j + c);
                    }
                }
                if (layout->pad_byte >= 0 && (padding == PS3_PAD_ALPHA || padding == PS3_PAD_RAW)) {
                    pattern[4 * j + layout->pad_byte] = (Uint8)(4 * j);
                } else if (layout->pad_byte >= 0 && padding == PS3_PAD_KEEP) {
                    /* The second operand is then the destination itself */
                    pattern[4 * j + layout->pad_byte] = (Uint8)(16 + 4 * j + layout->pad_byte);
                }
            }
            coder->perm[0] = PS3_Pattern(pattern);
            coder->pad = (PS3_VU8)PS3_Splat32((padding == PS3_PAD_ONES) ? 0xFFFFFFFFu : 0);
            coder->keep = (padding == PS3_PAD_KEEP) ? SDL_TRUE : SDL_FALSE;
        } else {
            /* 16 pixels in four vectors give 48 bytes in three; output vector
               k takes from input vectors k and k + 1 */
            for (k = 0; k < 3; ++k) {
                Uint8 pattern[16];
                for (j = 0; j < 16; ++j) {
                    const int byte = 16 * k + j, pixel = byte / 3, in_pixel = byte % 3;
                    int channel = 1;
                    for (c = 1; c < PS3_CHANNELS; ++c) {
                        if (PS3_ByteOf(layout, c) == in_pixel) {
                            channel = c;
                        }
                    }
                    pattern[j] = (Uint8)(16 * (pixel / 4 - k) + 4 * (pixel % 4) + channel);
                }
                coder->perm[k] = PS3_Pattern(pattern);
            }
        }
    } else if (layout->kind == PS3_KIND_PACKED) {
        Uint8 ar[16], gb[16];
        /* Eight pixels in two vectors give A << 8 | R and G << 8 | B in 16 bit lanes */
        for (j = 0; j < 8; ++j) {
            const int base = 16 * (j / 4) + 4 * (j % 4);
            ar[2 * j] = (Uint8)base;
            ar[2 * j + 1] = (Uint8)(base + 1);
            gb[2 * j] = (Uint8)(base + 2);
            gb[2 * j + 1] = (Uint8)(base + 3);
        }
        coder->perm[0] = PS3_Pattern(ar);
        coder->perm[1] = PS3_Pattern(gb);
        for (c = 0; c < PS3_CHANNELS; ++c) {
            const int bits = layout->bits[c];
            coder->shift[c] = PS3_Splat16((Uint32)layout->shift[c]);
            coder->cut[c] = PS3_Splat16(bits ? (Uint32)(8 - bits) : 8);
        }
    }
}

/* n pixels, a multiple of 16, from aligned 'in' to aligned 'argb' */
static void PS3_Decode(const PS3_Coder *coder, const Uint8 *in, Uint32 *argb, int n)
{
    const PS3_Layout *layout = &coder->layout;
    PS3_VU32 *out = (PS3_VU32 *)argb;
    int i;

    if (layout->kind == PS3_KIND_BYTES && layout->bpp == 4) {
        const PS3_VU32 *src = (const PS3_VU32 *)in;
        const PS3_VU8 perm = coder->perm[0];
        const PS3_VU32 fill = coder->fill;
        for (i = 0; i < n / 4; ++i) {
            out[i] = vec_or((PS3_VU32)vec_perm((PS3_VU8)src[i], (PS3_VU8)src[i], perm), fill);
        }
    } else if (layout->kind == PS3_KIND_BYTES) {
        const PS3_VU8 *src = (const PS3_VU8 *)in;
        const PS3_VU8 p0 = coder->perm[0], p1 = coder->perm[1], p2 = coder->perm[2], p3 = coder->perm[3];
        const PS3_VU32 fill = coder->fill;
        for (i = 0; i < n / 16; ++i, src += 3, out += 4) {
            out[0] = vec_or((PS3_VU32)vec_perm(src[0], src[1], p0), fill);
            out[1] = vec_or((PS3_VU32)vec_perm(src[0], src[1], p1), fill);
            out[2] = vec_or((PS3_VU32)vec_perm(src[1], src[2], p2), fill);
            out[3] = vec_or((PS3_VU32)vec_perm(src[2], src[2], p3), fill);
        }
    } else if (layout->kind == PS3_KIND_PACKED) {
        const PS3_VU16 zero = { 0, 0, 0, 0, 0, 0, 0, 0 };
        const PS3_VU16 eight = { 8, 8, 8, 8, 8, 8, 8, 8 };
        const PS3_VU16 sa = coder->shift[0], sr = coder->shift[1], sg = coder->shift[2], sb = coder->shift[3];
        const PS3_VU16 ma = coder->mask[0], mr = coder->mask[1], mg = coder->mask[2], mb = coder->mask[3];
        const PS3_VU16 ua = coder->mul[0], ur = coder->mul[1], ug = coder->mul[2], ub = coder->mul[3];
        const PS3_VU16 pa = coder->post[0], pr = coder->post[1], pg = coder->post[2], pb = coder->post[3];
        const PS3_VU16 fa = coder->fill16[0];
#define PS3_CHANNEL(p, s, m, u, q) vec_sr(vec_mladd(vec_and(vec_sr(p, s), m), u, zero), q)
#define PS3_DECODE8(p, o)                                                                       \
        {                                                                                       \
            const PS3_VU16 a = vec_or(PS3_CHANNEL(p, sa, ma, ua, pa), fa);                      \
            const PS3_VU16 ar = vec_or(vec_sl(a, eight), PS3_CHANNEL(p, sr, mr, ur, pr));       \
            const PS3_VU16 gb = vec_or(vec_sl(PS3_CHANNEL(p, sg, mg, ug, pg), eight),            \
                                       PS3_CHANNEL(p, sb, mb, ub, pb));                         \
            (o)[0] = (PS3_VU32)vec_mergeh(ar, gb);                                              \
            (o)[1] = (PS3_VU32)vec_mergel(ar, gb);                                              \
        }
        if (layout->bpp == 2) {
            const PS3_VU16 *src = (const PS3_VU16 *)in;
            for (i = 0; i < n / 8; ++i, out += 2) {
                const PS3_VU16 p = src[i];
                PS3_DECODE8(p, out);
            }
        } else {
            const PS3_VU8 *src = (const PS3_VU8 *)in;
            const PS3_VU8 zero8 = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
            for (i = 0; i < n / 16; ++i, out += 4) {
                const PS3_VU16 high = (PS3_VU16)vec_mergeh(zero8, src[i]);
                const PS3_VU16 low = (PS3_VU16)vec_mergel(zero8, src[i]);
                PS3_DECODE8(high, out);
                PS3_DECODE8(low, out + 2);
            }
        }
#undef PS3_DECODE8
#undef PS3_CHANNEL
    } else {
        /* ARGB2101010, as SDL's RGBA_FROM_ARGB2101010: the top 8 bits of
           each colour, and alpha's 2 bits repeated */
        const PS3_VU32 *src = (const PS3_VU32 *)in;
        const PS3_VU32 two = { 2, 2, 2, 2 }, four = { 4, 4, 4, 4 }, six = { 6, 6, 6, 6 };
        const PS3_VU32 s24 = { 24, 24, 24, 24 }, s26 = { 26, 26, 26, 26 }, s28 = { 28, 28, 28, 28 }, s30 = { 30, 30, 30, 30 };
        const PS3_VU32 mr = { 0xFF0000, 0xFF0000, 0xFF0000, 0xFF0000 };
        const PS3_VU32 mg = { 0xFF00, 0xFF00, 0xFF00, 0xFF00 };
        const PS3_VU32 mb = { 0xFF, 0xFF, 0xFF, 0xFF };
        for (i = 0; i < n / 4; ++i) {
            const PS3_VU32 p = src[i];
            const PS3_VU32 a = vec_sr(p, s30);
            const PS3_VU32 aa = vec_or(vec_or(vec_sl(a, s30), vec_sl(a, s28)), vec_or(vec_sl(a, s26), vec_sl(a, s24)));
            const PS3_VU32 rg = vec_or(vec_and(vec_sr(p, six), mr), vec_and(vec_sr(p, four), mg));
            out[i] = vec_or(vec_or(aa, rg), vec_and(vec_sr(p, two), mb));
        }
    }
}

/* n pixels, a multiple of 16, from aligned 'argb' to aligned 'out' */
static void PS3_Encode(const PS3_Coder *coder, const Uint32 *argb, Uint8 *out, int n)
{
    const PS3_Layout *layout = &coder->layout;
    const PS3_VU32 *src = (const PS3_VU32 *)argb;
    int i;

    if (layout->kind == PS3_KIND_BYTES && layout->bpp == 4) {
        PS3_VU8 *dst = (PS3_VU8 *)out;
        const PS3_VU8 perm = coder->perm[0], pad = coder->pad;
        if (coder->keep) {
            for (i = 0; i < n / 4; ++i) {
                dst[i] = vec_perm((PS3_VU8)src[i], dst[i], perm);
            }
        } else {
            for (i = 0; i < n / 4; ++i) {
                dst[i] = vec_perm((PS3_VU8)src[i], pad, perm);
            }
        }
    } else if (layout->kind == PS3_KIND_BYTES) {
        PS3_VU8 *dst = (PS3_VU8 *)out;
        const PS3_VU8 p0 = coder->perm[0], p1 = coder->perm[1], p2 = coder->perm[2];
        for (i = 0; i < n / 16; ++i, src += 4, dst += 3) {
            dst[0] = vec_perm((PS3_VU8)src[0], (PS3_VU8)src[1], p0);
            dst[1] = vec_perm((PS3_VU8)src[1], (PS3_VU8)src[2], p1);
            dst[2] = vec_perm((PS3_VU8)src[2], (PS3_VU8)src[3], p2);
        }
    } else if (layout->kind == PS3_KIND_PACKED) {
        const PS3_VU16 eight = { 8, 8, 8, 8, 8, 8, 8, 8 };
        const PS3_VU16 low = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
        const PS3_VU8 par = coder->perm[0], pgb = coder->perm[1];
        const PS3_VU16 sa = coder->shift[0], sr = coder->shift[1], sg = coder->shift[2], sb = coder->shift[3];
        const PS3_VU16 ca = coder->cut[0], cr = coder->cut[1], cg = coder->cut[2], cb = coder->cut[3];
#define PS3_ENCODE8(s0, s1, o)                                                                    \
        {                                                                                         \
            const PS3_VU16 ar = (PS3_VU16)vec_perm((PS3_VU8)(s0), (PS3_VU8)(s1), par);            \
            const PS3_VU16 gb = (PS3_VU16)vec_perm((PS3_VU8)(s0), (PS3_VU8)(s1), pgb);            \
            const PS3_VU16 a = vec_sl(vec_sr(vec_sr(ar, eight), ca), sa);                         \
            const PS3_VU16 r = vec_sl(vec_sr(vec_and(ar, low), cr), sr);                          \
            const PS3_VU16 g = vec_sl(vec_sr(vec_sr(gb, eight), cg), sg);                         \
            const PS3_VU16 b = vec_sl(vec_sr(vec_and(gb, low), cb), sb);                          \
            (o) = vec_or(vec_or(a, r), vec_or(g, b));                                             \
        }
        if (layout->bpp == 2) {
            PS3_VU16 *dst = (PS3_VU16 *)out;
            for (i = 0; i < n / 8; ++i, src += 2) {
                PS3_ENCODE8(src[0], src[1], dst[i]);
            }
        } else {
            PS3_VU8 *dst = (PS3_VU8 *)out;
            for (i = 0; i < n / 16; ++i, src += 4) {
                PS3_VU16 first, second;
                PS3_ENCODE8(src[0], src[1], first);
                PS3_ENCODE8(src[2], src[3], second);
                dst[i] = vec_pack(first, second);
            }
        }
#undef PS3_ENCODE8
    } else {
        /* ARGB2101010, as SDL's ARGB2101010_FROM_RGBA: v ? (v << 2) | 3 : 0
           for each colour, and (a * 3) / 255 for alpha */
        PS3_VU32 *dst = (PS3_VU32 *)out;
        const PS3_VU32 zero = { 0, 0, 0, 0 };
        const PS3_VU32 two = { 2, 2, 2, 2 }, three = { 3, 3, 3, 3 }, byte = { 0xFF, 0xFF, 0xFF, 0xFF };
        const PS3_VU32 s8 = { 8, 8, 8, 8 }, s10 = { 10, 10, 10, 10 }, s16 = { 16, 16, 16, 16 };
        const PS3_VU32 s20 = { 20, 20, 20, 20 }, s24 = { 24, 24, 24, 24 }, s30 = { 30, 30, 30, 30 };
        const PS3_VU32 t1 = { 84, 84, 84, 84 }, t2 = { 169, 169, 169, 169 }, t3 = { 254, 254, 254, 254 };
#define PS3_WIDEN(v) vec_andc(vec_or(vec_sl(v, two), three), (PS3_VU32)vec_cmpeq(v, zero))
        for (i = 0; i < n / 4; ++i) {
            const PS3_VU32 p = src[i];
            const PS3_VU32 a = vec_sr(p, s24);
            const PS3_VU32 r = vec_and(vec_sr(p, s16), byte);
            const PS3_VU32 g = vec_and(vec_sr(p, s8), byte);
            const PS3_VU32 b = vec_and(p, byte);
            const PS3_VU32 a2 = vec_sub(vec_sub(vec_sub(zero, (PS3_VU32)vec_cmpgt(a, t1)), (PS3_VU32)vec_cmpgt(a, t2)),
                                        (PS3_VU32)vec_cmpgt(a, t3));
            dst[i] = vec_or(vec_or(vec_sl(a2, s30), vec_sl(PS3_WIDEN(r), s20)),
                            vec_or(vec_sl(PS3_WIDEN(g), s10), PS3_WIDEN(b)));
        }
#undef PS3_WIDEN
    }
}

/* What SDL_ConvertPixels() puts in the padding byte when converting from one
   format to another, asked once for each pair */
#define PS3_PADDING_CACHE 64

static struct
{
    Uint32 src_format, dst_format;
    PS3_Padding padding;
} PS3_padding_cache[PS3_PADDING_CACHE];
static SDL_atomic_t PS3_padding_count;
static SDL_SpinLock PS3_padding_lock;

static PS3_Padding PS3_GetPadding(const PS3_Layout *src, const PS3_Layout *dst)
{
    PS3_VU32 probe[4], encoded[4], decoded[4];
    Uint8 sdl[8];
    PS3_Coder coder;
    PS3_Padding padding;
    int i, count = SDL_AtomicGet(&PS3_padding_count);
    Uint8 x0, x1;

    if (dst->pad_byte < 0) {
        return PS3_PAD_ZERO; /* nowhere to put it */
    }
    for (i = 0; i < count; ++i) {
        if (PS3_padding_cache[i].src_format == src->format && PS3_padding_cache[i].dst_format == dst->format) {
            return PS3_padding_cache[i].padding;
        }
    }

    /* Two pixels with different alpha (or padding) in the source format */
    SDL_zeroa(probe);
    ((Uint32 *)probe)[0] = 0x40336699u;
    ((Uint32 *)probe)[1] = 0x9E3779B1u;
    PS3_SetupEncoder(&coder, src, PS3_PAD_ALPHA);
    if (src->format == SDL_PIXELFORMAT_ARGB8888) {
        SDL_memcpy(encoded, probe, sizeof(probe));
    } else {
        PS3_Encode(&coder, (const Uint32 *)probe, (Uint8 *)encoded, 16);
    }
    PS3_SetupDecoder(&coder, src, SDL_FALSE);
    PS3_Decode(&coder, (const Uint8 *)encoded, (Uint32 *)decoded, 16);

    SDL_memset(sdl, 0x5A, sizeof(sdl));
    if (SDL_ConvertPixels(2, 1, src->format, encoded, 4 * src->bpp, dst->format, sdl, 8) < 0) {
        padding = PS3_PAD_SDL;
    } else {
        x0 = sdl[dst->pad_byte];
        x1 = sdl[4 + dst->pad_byte];
        if (x0 == 0x5A && x1 == 0x5A) {
            padding = PS3_PAD_KEEP;
        } else if (x0 == 0 && x1 == 0) {
            padding = PS3_PAD_ZERO;
        } else if (x0 == 0xFF && x1 == 0xFF) {
            padding = PS3_PAD_ONES;
        } else if (x0 == (Uint8)(((Uint32 *)decoded)[0] >> 24) && x1 == (Uint8)(((Uint32 *)decoded)[1] >> 24)) {
            padding = PS3_PAD_ALPHA;
        } else if (src->pad_byte >= 0 && x0 == ((Uint8 *)encoded)[src->pad_byte] &&
                   x1 == ((Uint8 *)encoded)[4 + src->pad_byte]) {
            padding = PS3_PAD_RAW;
        } else {
            padding = PS3_PAD_SDL;
        }
    }

    SDL_AtomicLock(&PS3_padding_lock);
    count = SDL_AtomicGet(&PS3_padding_count);
    if (count < PS3_PADDING_CACHE) {
        PS3_padding_cache[count].src_format = src->format;
        PS3_padding_cache[count].dst_format = dst->format;
        PS3_padding_cache[count].padding = padding;
        SDL_MemoryBarrierRelease();
        SDL_AtomicSet(&PS3_padding_count, count + 1);
    }
    SDL_AtomicUnlock(&PS3_padding_lock);
    return padding;
}

int PS3_ConvertPixels(int width, int height,
                      Uint32 src_format, const void *src, int src_pitch,
                      Uint32 dst_format, void *dst, int dst_pitch, SDL_bool exact_padding)
{
    PS3_Layout src_layout, dst_layout;
    PS3_Coder decoder, encoder;
    PS3_VU32 in_buffer[PS3_CHUNK], argb_buffer[PS3_CHUNK / 4], out_buffer[PS3_CHUNK];
    const SDL_bool decode = (src_format != SDL_PIXELFORMAT_ARGB8888) ? SDL_TRUE : SDL_FALSE;
    /* RGB888 is ARGB8888 with a padding byte, which may then be anything */
    const SDL_bool encode = (dst_format != SDL_PIXELFORMAT_ARGB8888 &&
                             (dst_format != SDL_PIXELFORMAT_RGB888 || exact_padding)) ? SDL_TRUE : SDL_FALSE;
    PS3_Padding padding;
    int x, y;

    if (src_format == dst_format || width <= 0 || height <= 0 ||
        !PS3_GetLayout(src_format, &src_layout) || !PS3_GetLayout(dst_format, &dst_layout)) {
        return SDL_ConvertPixels(width, height, src_format, src, src_pitch, dst_format, dst, dst_pitch);
    }
    padding = exact_padding ? PS3_GetPadding(&src_layout, &dst_layout) : PS3_PAD_ZERO;
    if (padding == PS3_PAD_SDL) {
        return SDL_ConvertPixels(width, height, src_format, src, src_pitch, dst_format, dst, dst_pitch);
    }
    PS3_SetupDecoder(&decoder, &src_layout, (padding == PS3_PAD_RAW) ? SDL_TRUE : SDL_FALSE);
    PS3_SetupEncoder(&encoder, &dst_layout, padding);

    for (y = 0; y < height; ++y) {
        const Uint8 *src_row = (const Uint8 *)src + (ptrdiff_t)y * src_pitch;
        Uint8 *dst_row = (Uint8 *)dst + (ptrdiff_t)y * dst_pitch;
        for (x = 0; x < width; x += PS3_CHUNK) {
            /* Whole chunks are read and written in place when aligned */
            const int n = SDL_min(PS3_CHUNK, width - x);
            const int rounded = (n + 15) & ~15;
            const SDL_bool whole = (n == PS3_CHUNK) ? SDL_TRUE : SDL_FALSE;
            const Uint8 *in = src_row + (size_t)x * src_layout.bpp;
            Uint8 *out = dst_row + (size_t)x * dst_layout.bpp;
            const SDL_bool out_aligned = (whole && !((uintptr_t)out & 15)) ? SDL_TRUE : SDL_FALSE;
            const Uint32 *argb;
            const Uint8 *result;

            if (!whole || ((uintptr_t)in & 15)) {
                SDL_memcpy(in_buffer, in, (size_t)n * src_layout.bpp);
                in = (const Uint8 *)in_buffer;
            }
            argb = (const Uint32 *)in;
            if (decode) {
                Uint32 *to = (!encode && out_aligned) ? (Uint32 *)out : (Uint32 *)argb_buffer;
                PS3_Decode(&decoder, in, to, rounded);
                argb = to;
            }
            result = (const Uint8 *)argb;
            if (encode) {
                Uint8 *to = out_aligned ? out : (Uint8 *)out_buffer;
                if (encoder.keep && to != out) {
                    SDL_memcpy(to, out, (size_t)n * dst_layout.bpp);
                }
                PS3_Encode(&encoder, argb, to, rounded);
                result = to;
            }
            if (result != out) {
                SDL_memcpy(out, result, (size_t)n * dst_layout.bpp);
            }
        }
    }
    return 0;
}

SDL_bool PS3_GetPackLayout(Uint32 src_format, Uint32 dst_format, PS3_PackLayout *pack)
{
    PS3_Layout src_layout, dst_layout;
    PS3_Padding padding;
    int c, i, pad_slot;

    if (!PS3_GetLayout(src_format, &src_layout) || !PS3_GetLayout(dst_format, &dst_layout)) {
        return SDL_FALSE;
    }
    padding = PS3_GetPadding(&src_layout, &dst_layout);
    switch (padding) {
    case PS3_PAD_ZERO:
        pad_slot = PS3_SLOT_ZERO;
        break;
    case PS3_PAD_ONES:
        pad_slot = PS3_SLOT_ONES;
        break;
    case PS3_PAD_ALPHA:
        pad_slot = PS3_SLOT_A;
        break;
    case PS3_PAD_RAW:
        pad_slot = PS3_SLOT_RAW;
        break;
    case PS3_PAD_KEEP:
        pad_slot = PS3_SLOT_KEEP;
        break;
    default:
        return SDL_FALSE;
    }

    SDL_zerop(pack);
    if (dst_layout.kind == PS3_KIND_BYTES) {
        pack->kind = (dst_layout.bpp == 4) ? PS3_PACK_BYTES32 : PS3_PACK_BYTES24;
        for (i = 0; i < 4; ++i) {
            pack->slots[i] = PS3_SLOT_ZERO;
        }
        for (c = 0; c < PS3_CHANNELS; ++c) {
            if (dst_layout.bits[c]) {
                pack->slots[PS3_ByteOf(&dst_layout, c)] = c;
            }
        }
        if (dst_layout.pad_byte >= 0) {
            pack->slots[dst_layout.pad_byte] = pad_slot;
        }
    } else if (dst_layout.kind == PS3_KIND_PACKED) {
        /* Fields from the highest bit down; bits without a channel are 0, as
           PS3_Encode() leaves them. Unused fields go first. */
        int fields[8], field_bits[8], count = 0, top = dst_layout.bpp * 8;
        for (;;) {
            int next = -1;
            for (c = 0; c < PS3_CHANNELS; ++c) {
                if (dst_layout.bits[c] && dst_layout.shift[c] + dst_layout.bits[c] <= top &&
                    (next < 0 || dst_layout.shift[c] > dst_layout.shift[next])) {
                    next = c;
                }
            }
            if (next < 0) {
                if (top > 0) {
                    fields[count] = PS3_SLOT_ZERO;
                    field_bits[count++] = top;
                }
                break;
            }
            if (dst_layout.shift[next] + dst_layout.bits[next] < top) {
                fields[count] = PS3_SLOT_ZERO;
                field_bits[count++] = top - dst_layout.shift[next] - dst_layout.bits[next];
            }
            fields[count] = next;
            field_bits[count++] = dst_layout.bits[next];
            top = dst_layout.shift[next];
            if (count > 4) {
                return SDL_FALSE;
            }
        }
        if (count > 4) {
            return SDL_FALSE;
        }
        pack->kind = (dst_layout.bpp == 2) ? PS3_PACK_16 : PS3_PACK_8;
        for (i = 0; i < 4; ++i) {
            const int from = i - (4 - count);
            pack->slots[i] = (from >= 0) ? fields[from] : PS3_SLOT_ZERO;
            pack->bits[i] = (from >= 0) ? field_bits[from] : 0;
        }
    } else {
        pack->kind = PS3_PACK_WIDE;
        for (i = 0; i < 4; ++i) {
            pack->slots[i] = i;
        }
    }
    return SDL_TRUE;
}

#endif /* SDL_VIDEO_RENDER_PS3 */

/* vi: set ts=4 sw=4 expandtab: */
