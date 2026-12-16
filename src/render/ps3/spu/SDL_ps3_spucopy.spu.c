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

/* SPU program of the PS3 render driver, which copies texture updates.

   Each SPU thread waits for a signal from the PPU, reads the copy request
   from main memory, copies its share of the rows with DMA through its local
   store, and reports back by writing the request number into main memory.
   A signal of 0 ends the thread.

   DMA moves aligned 16 byte blocks, and the source rows can start anywhere,
   so the blocks around each piece of a row are read and shifted into place.
   Reading whole blocks never touches a page the source doesn't. The
   destination rows are aligned and end in at least as much padding as the
   last block needs.

   Built into SDL_spu_ps3_compiled.h by build_spu.bat. */

#include <stdint.h>
#include <spu_intrinsics.h>
#include <spu_mfcio.h>
#include <sys/spu_thread.h>

#define PIECE    (16384 - 128) /* with the blocks around it, fits in one DMA */
#define NUM_BUFS 4

/* Must match SDL_PS3render.c */
typedef struct
{
    uint64_t src;
    uint64_t dst;
    uint32_t src_pitch;
    uint32_t dst_pitch;
    uint32_t row_bytes; /* dst and dst_pitch are multiples of 16 */
    uint32_t rows;
    uint32_t threads;
    uint32_t pad[23];
} CopyRequest;

typedef struct
{
    uint32_t done; /* the number of the request last finished */
    uint32_t pad[31];
} CopyDone;

static CopyRequest request __attribute__((aligned(128)));
static CopyDone done __attribute__((aligned(128)));
static uint8_t bufs[NUM_BUFS][PIECE + 128] __attribute__((aligned(128)));
static uint32_t pieces_per_row;

static void Wait(unsigned int tag)
{
    mfc_write_tag_mask(1 << tag);
    mfc_read_tag_status_all();
}

/* Rows longer than a DMA are copied in pieces */
static void GetPiece(uint32_t piece, uint32_t *src_offset, uint32_t *dst_offset, uint32_t *size)
{
    const uint32_t row = piece / pieces_per_row;
    const uint32_t offset = (piece % pieces_per_row) * PIECE;

    *src_offset = row * request.src_pitch + offset;
    *dst_offset = row * request.dst_pitch + offset;
    *size = (request.row_bytes - offset < PIECE) ? request.row_bytes - offset : PIECE;
}

static void Get(uint32_t piece)
{
    const unsigned int buf = piece % NUM_BUFS;
    uint32_t src_offset, dst_offset, size;
    uint64_t src;

    GetPiece(piece, &src_offset, &dst_offset, &size);
    src = request.src + src_offset;
    /* Fenced, so it waits for the put from the same buffer before it */
    mfc_getf(bufs[buf], src & ~15ULL, ((src & 15) + size + 15) & ~15, buf, 0, 0);
}

/* Moves a piece read from a source 'shift' bytes past a block boundary to
   the start of its buffer */
static void Shift(unsigned int buf, uint32_t shift, uint32_t size)
{
    static const vec_ushort8 bytes = { 0x0001, 0x0203, 0x0405, 0x0607, 0x0809, 0x0a0b, 0x0c0d, 0x0e0f };
    const vec_uchar16 pattern = (vec_uchar16)spu_add(bytes, spu_splats((unsigned short)(shift * 0x0101)));
    vec_uchar16 *q = (vec_uchar16 *)bufs[buf];
    const uint32_t n = (size + 15) / 16;
    uint32_t i;

    for (i = 0; i < n; ++i) {
        q[i] = spu_shuffle(q[i], q[i + 1], pattern);
    }
}

int main(uint64_t request_ea, uint64_t done_ea, uint64_t index)
{
    for (;;) {
        const uint32_t number = spu_read_signal1();
        uint32_t pieces, first, last, i;

        if (number == 0) {
            break;
        }
        mfc_get(&request, request_ea, sizeof(request), 0, 0, 0);
        Wait(0);

        /* This thread's share is a run of pieces */
        pieces_per_row = (request.row_bytes + PIECE - 1) / PIECE;
        pieces = pieces_per_row * request.rows;
        first = (uint32_t)((uint64_t)pieces * index / request.threads);
        last = (uint32_t)((uint64_t)pieces * (index + 1) / request.threads);

        /* Keep NUM_BUFS - 1 gets in flight, each buffer with its own tag */
        for (i = first; i < last && i < first + NUM_BUFS - 1; ++i) {
            Get(i);
        }
        for (i = first; i < last; ++i) {
            const unsigned int buf = i % NUM_BUFS;
            uint32_t src_offset, dst_offset, size;

            GetPiece(i, &src_offset, &dst_offset, &size);
            Wait(buf);
            if ((request.src + src_offset) & 15) {
                Shift(buf, (uint32_t)((request.src + src_offset) & 15), size);
            }
            mfc_put(bufs[buf], request.dst + dst_offset, (size + 15) & ~15, buf, 0, 0);
            if (i + NUM_BUFS - 1 < last) {
                Get(i + NUM_BUFS - 1);
            }
        }
        for (i = 0; i < NUM_BUFS; ++i) {
            Wait(i);
        }

        /* Everything is written before this */
        done.done = number;
        mfc_put(&done, done_ea, sizeof(done), 0, 0, 0);
        Wait(0);
    }
    sys_spu_thread_exit(0);
    return 0;
}
