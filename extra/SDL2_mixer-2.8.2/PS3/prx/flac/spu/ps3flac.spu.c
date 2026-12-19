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

/* SPURS task that decodes FLAC frames for SDL_mixer on the PS3 (see
   src/codecs/music_ps3flac.c), one task for each stream.

   The PPU finds the frames and checks their headers; this decodes the
   subframes (constant, verbatim, fixed and LPC prediction, with Rice coded
   residuals), undoes the stereo decorrelation, checks the frame's CRC-16
   and gives the audio as interleaved 16-bit samples, made the way
   music_flac.c makes them from libFLAC's: shifted down from more bits, up
   from fewer. A frame that doesn't decode, or whose CRC is wrong, is given
   as silence, as libFLAC does.

   Frames don't depend on each other, so nothing is kept between them; the
   buffers are in the task's volatile area. */

#include <stdint.h>
#include <stdlib.h> /* CELL_SPU_LS_PARAM */
#include <string.h>
#include <spu_intrinsics.h>
#include <spu_mfcio.h>
#include <cell/spurs/task.h>

#include "../ps3flac_shared.h"

/* No heap, a stack of PS3FLAC_STACK bytes (it takes only a number); the
   rest of the LS is the volatile area */
CELL_SPU_LS_PARAM(0, 16 * 1024);

#define DMA_MAX 16384

static PS3Flac_Control control __attribute__((aligned(128)));
static PS3Flac_Done done __attribute__((aligned(128)));
static PS3Flac_Desc desc __attribute__((aligned(16)));

static uint8_t *input;    /* the frame, from a 16 byte boundary, and 32 bytes to spare */
static int32_t *decoded[2];
static int16_t *output;   /* the interleaved audio: over the left channel when
                             stereo is decorrelated, otherwise over decoded[1] */

static uint16_t crc16_table[256];

static void Wait(void)
{
    mfc_write_tag_mask(1);
    mfc_read_tag_status_all();
}

static void Get(void *ls, uint64_t ea, uint32_t size)
{
    uint8_t *p = (uint8_t *)ls;

    while (size) {
        const uint32_t n = size < DMA_MAX ? size : DMA_MAX;
        mfc_get(p, ea, n, 0, 0, 0);
        p += n;
        ea += n;
        size -= n;
    }
    Wait();
}

static void Put(const void *ls, uint64_t ea, uint32_t size)
{
    const uint8_t *p = (const uint8_t *)ls;

    while (size) {
        const uint32_t n = size < DMA_MAX ? size : DMA_MAX;
        mfc_put((void *)p, ea, n, 0, 0, 0);
        p += n;
        ea += n;
        size -= n;
    }
    Wait();
}

static void MakeCRCTable(void)
{
    uint32_t i, j;

    for (i = 0; i < 256; ++i) {
        uint32_t crc = i << 8;
        for (j = 0; j < 8; ++j) {
            crc = (crc & 0x8000) ? ((crc << 1) ^ 0x8005) : (crc << 1);
        }
        crc16_table[i] = (uint16_t)crc;
    }
}

static uint32_t CRC16(const uint8_t *p, uint32_t bytes)
{
    uint32_t crc = 0;

    while (bytes--) {
        crc = ((crc << 8) ^ crc16_table[((crc >> 8) ^ *p++) & 0xFF]) & 0xFFFF;
    }
    return crc;
}

/* The 32 bits of input starting at bit pos */
static inline uint32_t Peek32(uint32_t pos)
{
    const uint32_t byte = pos >> 3;
    const qword *q = (const qword *)(input + (byte & ~15U));
    const int shift = (int)(byte & 15);
    qword r = si_or(si_shlqby(q[0], si_from_int(shift)), si_rotqmby(q[1], si_from_int(shift - 16)));

    r = si_shlqbi(r, si_from_uint(pos & 7));
    return si_to_uint(r);
}

static inline uint32_t ReadBits(uint32_t *pos, uint32_t bits)
{
    const uint32_t v = Peek32(*pos);

    *pos += bits;
    return bits ? (v >> (32 - bits)) : 0;
}

static inline int32_t ReadSigned(uint32_t *pos, uint32_t bits)
{
    const uint32_t v = Peek32(*pos);

    *pos += bits;
    return bits ? ((int32_t)v >> (32 - bits)) : 0;
}

static inline uint32_t CountLeadingZeros(uint32_t v)
{
    return spu_extract(spu_cntlz(spu_promote(v, 0)), 0);
}

/* The residual of a subframe into dst[order..blocksize) */
static int ReadResidual(uint32_t *pos, uint32_t limit, int32_t *dst, uint32_t blocksize, uint32_t order)
{
    const uint32_t method = ReadBits(pos, 2);
    uint32_t param_bits, escape, partition_order, partitions, partition_samples, p;
    uint32_t i = order;
    uint32_t bp;

    if (method > 1) {
        return -1;
    }
    param_bits = method ? 5 : 4;
    escape = method ? 31 : 15;
    partition_order = ReadBits(pos, 4);
    partitions = 1U << partition_order;
    partition_samples = blocksize >> partition_order;
    if (partition_samples < order || (partition_order && (blocksize & (partitions - 1)))) {
        return -1;
    }

    bp = *pos;
    for (p = 0; p < partitions; ++p) {
        const uint32_t param = ReadBits(&bp, param_bits);
        const uint32_t end = (p + 1) * partition_samples;

        if (param == escape) {
            const uint32_t bits = ReadBits(&bp, 5);
            for (; i < end; ++i) {
                dst[i] = ReadSigned(&bp, bits);
            }
        } else {
            for (; i < end; ++i) {
                uint32_t w = Peek32(bp), q = 0, z, v;

                while (w == 0) {
                    q += 32;
                    bp += 32;
                    if (bp > limit) {
                        return -1;
                    }
                    w = Peek32(bp);
                }
                z = CountLeadingZeros(w);
                q += z;
                bp += z + 1;
                v = (q << param) | ReadBits(&bp, param);
                dst[i] = (int32_t)(v >> 1) ^ -(int32_t)(v & 1);
            }
        }
        if (bp > limit) {
            return -1;
        }
    }
    *pos = bp;
    return 0;
}

static void RestoreFixed(int32_t *d, uint32_t blocksize, uint32_t order)
{
    uint32_t i;

    switch (order) {
    case 1:
        for (i = 1; i < blocksize; ++i) {
            d[i] += d[i - 1];
        }
        break;
    case 2:
        for (i = 2; i < blocksize; ++i) {
            d[i] += 2 * d[i - 1] - d[i - 2];
        }
        break;
    case 3:
        for (i = 3; i < blocksize; ++i) {
            d[i] += 3 * (d[i - 1] - d[i - 2]) + d[i - 3];
        }
        break;
    case 4:
        for (i = 4; i < blocksize; ++i) {
            d[i] += 4 * (d[i - 1] + d[i - 3]) - 6 * d[i - 2] - d[i - 4];
        }
        break;
    default:
        break;
    }
}

/* Decodes a subframe of bps bits into dst */
static int ReadSubframe(uint32_t *pos, uint32_t limit, int32_t *dst, uint32_t blocksize, uint32_t bps)
{
    uint32_t type, wasted = 0, i;

    if (ReadBits(pos, 1) != 0) {
        return -1;
    }
    type = ReadBits(pos, 6);
    if (ReadBits(pos, 1)) {
        /* Bits of zeros below every sample, as a unary count */
        wasted = 1;
        while (ReadBits(pos, 1) == 0) {
            if (++wasted >= bps) {
                return -1;
            }
        }
        bps -= wasted;
    }

    if (type == 0) {
        const int32_t v = ReadSigned(pos, bps);
        for (i = 0; i < blocksize; ++i) {
            dst[i] = v;
        }
    } else if (type == 1) {
        for (i = 0; i < blocksize; ++i) {
            dst[i] = ReadSigned(pos, bps);
        }
    } else if (type >= 8 && type <= 12) {
        const uint32_t order = type - 8;
        if (order > blocksize) {
            return -1;
        }
        for (i = 0; i < order; ++i) {
            dst[i] = ReadSigned(pos, bps);
        }
        if (ReadResidual(pos, limit, dst, blocksize, order) < 0) {
            return -1;
        }
        RestoreFixed(dst, blocksize, order);
    } else if (type >= 32) {
        const uint32_t order = type - 31;
        int32_t coefs[32];
        uint32_t precision, j;
        int32_t shift;

        if (order > blocksize) {
            return -1;
        }
        for (i = 0; i < order; ++i) {
            dst[i] = ReadSigned(pos, bps);
        }
        precision = ReadBits(pos, 4) + 1;
        if (precision == 16) {
            return -1;
        }
        shift = ReadSigned(pos, 5);
        if (shift < 0) {
            return -1;
        }
        for (j = 0; j < order; ++j) {
            coefs[j] = ReadSigned(pos, precision);
        }
        if (ReadResidual(pos, limit, dst, blocksize, order) < 0) {
            return -1;
        }
        /* As libFLAC: 32-bit sums when they can't overflow */
        if (bps + precision + (31 - CountLeadingZeros(order)) <= 32) {
            for (i = order; i < blocksize; ++i) {
                int32_t sum = 0;
                for (j = 0; j < order; ++j) {
                    sum += coefs[j] * dst[i - j - 1];
                }
                dst[i] += sum >> shift;
            }
        } else {
            for (i = order; i < blocksize; ++i) {
                int64_t sum = 0;
                for (j = 0; j < order; ++j) {
                    sum += (int64_t)coefs[j] * dst[i - j - 1];
                }
                dst[i] += (int32_t)(sum >> shift);
            }
        }
    } else {
        return -1;
    }

    if (wasted) {
        for (i = 0; i < blocksize; ++i) {
            dst[i] = (int32_t)((uint32_t)dst[i] << wasted);
        }
    }
    return 0;
}

/* Writes a channel into the interleaved output as 16-bit samples */
static void Store(const int32_t *src, uint32_t channel, uint32_t channels, uint32_t blocksize, uint32_t bps)
{
    int16_t *dst = output + channel;
    uint32_t i;

    if (bps >= 16) {
        const uint32_t shift = bps - 16;
        for (i = 0; i < blocksize; ++i) {
            *dst = (int16_t)(src[i] >> shift);
            dst += channels;
        }
    } else {
        const uint32_t shift = 16 - bps;
        for (i = 0; i < blocksize; ++i) {
            *dst = (int16_t)((uint32_t)src[i] << shift);
            dst += channels;
        }
    }
}

/* Decodes the frame in desc into output */
static int DecodeFrame(uint32_t offset, uint32_t channels)
{
    const uint32_t blocksize = desc.blocksize;
    const uint32_t bps = desc.bps;
    const uint32_t a = desc.assignment;
    const uint32_t limit = (offset + desc.bytes) * 8;
    uint32_t pos = (offset + desc.header) * 8;
    uint32_t c, i, end;

    if (a <= 7) {
        if (a + 1 != channels) {
            return -1;
        }
        for (c = 0; c < channels; ++c) {
            if (ReadSubframe(&pos, limit, decoded[0], blocksize, bps) < 0 || pos > limit) {
                return -1;
            }
            Store(decoded[0], c, channels, blocksize, bps);
        }
    } else if (a <= 10 && channels == 2) {
        int32_t *l = decoded[0], *r = decoded[1];

        /* The side channel has a bit more */
        if (ReadSubframe(&pos, limit, l, blocksize, bps + (a == 9)) < 0 ||
            ReadSubframe(&pos, limit, r, blocksize, bps + (a != 9)) < 0 || pos > limit) {
            return -1;
        }
        if (a == 8) {          /* left, side */
            for (i = 0; i < blocksize; ++i) {
                r[i] = l[i] - r[i];
            }
        } else if (a == 9) {   /* side, right */
            for (i = 0; i < blocksize; ++i) {
                l[i] += r[i];
            }
        } else {               /* mid, side */
            for (i = 0; i < blocksize; ++i) {
                const int32_t side = r[i];
                const int32_t mid = (int32_t)(((uint32_t)l[i] << 1) | (side & 1));
                l[i] = (mid + side) >> 1;
                r[i] = (mid - side) >> 1;
            }
        }
        /* Into l's memory: each sample is read before the bytes that held
           it are written */
        Store(l, 0, 2, blocksize, bps);
        Store(r, 1, 2, blocksize, bps);
    } else {
        return -1;
    }

    /* The CRC-16 of the whole frame follows, from a byte boundary */
    end = (pos + 7) >> 3;
    if (end + 2 > offset + desc.bytes) {
        return -1;
    }
    if (CRC16(input + offset, end - offset) != ((uint32_t)input[end] << 8 | input[end + 1])) {
        return -1;
    }
    return 0;
}

static void DoFrame(void)
{
    const uint64_t start = desc.frame & ~15ULL;
    const uint32_t offset = (uint32_t)(desc.frame - start);
    const uint32_t channels = control.channels;
    const uint32_t out_bytes = (desc.blocksize * channels * sizeof(int16_t) + 15) & ~15U;
    uint32_t size;

    output = (desc.assignment >= 8 && channels == 2) ? (int16_t *)decoded[0] : (int16_t *)decoded[1];
    desc.result = PS3FLAC_RESULT_ERROR;
    if (desc.blocksize <= control.max_blocksize && desc.bytes <= control.max_bytes &&
        desc.bps <= PS3FLAC_MAX_BPS && desc.bps >= 4 && desc.header < desc.bytes) {
        size = (offset + desc.bytes + 15) & ~15U;
        Get(input, start, size);
        memset(input + size, 0, 32);
        if (DecodeFrame(offset, channels) == 0) {
            desc.result = PS3FLAC_RESULT_OK;
        }
    }
    if (desc.result != PS3FLAC_RESULT_OK) {
        memset(output, 0, out_bytes);
    }
    Put(output, desc.out, out_bytes);
}

int cellSpursTaskMain(qword argTask, uint64_t argTaskset)
{
    const uint64_t control_ea = spu_extract((vec_ullong2)argTask, 0);
    const uint64_t done_ea = spu_extract((vec_ullong2)argTask, 1);
    void *volatile_area;
    uint32_t volatile_size;
    uint8_t *area;
    uint32_t area_size;

    (void)argTaskset;
    if (cellSpursGetTaskVolatileArea(&volatile_area, &volatile_size) != CELL_OK) {
        return 1;
    }
    area = (uint8_t *)(((uintptr_t)volatile_area + 127) & ~(uintptr_t)127);
    area_size = volatile_size - (uint32_t)(area - (uint8_t *)volatile_area);
    MakeCRCTable();

    for (;;) {
        uint32_t in_size, dec_size, second_size;

        cellSpursWaitSignal();
        Get(&control, control_ea, sizeof(control));
        if (control.quit) {
            break;
        }

        /* Where the buffers go */
        in_size = (control.max_bytes + 16 + 15 + 32 + 127) & ~127U;
        dec_size = (control.max_blocksize * sizeof(int32_t) + 127) & ~127U;
        second_size = (control.max_blocksize * control.channels * sizeof(int16_t) + 127) & ~127U;
        if (second_size < dec_size) {
            second_size = dec_size;
        }
        done.ls_needed = in_size + dec_size + second_size;
        done.ls_free = area_size;
        if (done.ls_needed > area_size || control.channels < 1 || control.channels > PS3FLAC_MAX_CHANNELS) {
            done.status = PS3FLAC_STATUS_NO_ROOM;
            Put(&done, done_ea, sizeof(done));
            continue;
        }
        input = area;
        decoded[0] = (int32_t *)(area + in_size);
        decoded[1] = (int32_t *)(area + in_size + dec_size);
        done.status = PS3FLAC_STATUS_READY;

        while (done.done != control.submitted) {
            const uint64_t desc_ea = control.ring + (done.done % PS3FLAC_RING) * sizeof(PS3Flac_Desc);

            Get(&desc, desc_ea, sizeof(desc));
            DoFrame();
            Put(&desc, desc_ea, sizeof(desc));
            ++done.done;
            Put(&done, done_ea, sizeof(done));

            /* Give way to more important work, such as SDL's mixing */
            if (done.done != control.submitted &&
                (cellSpursTaskPoll() & CELL_SPURS_TASK_POLL_FOUND_WORKLOAD)) {
                cellSpursYield();
            }
            Get(&control, control_ea, sizeof(control));
        }
        Put(&done, done_ea, sizeof(done));
    }
    return 0;
}

/* vi: set ts=4 sw=4 expandtab: */
