/*
  SPU side of the benchcopy SPU copy test.

  Each SPU thread waits for a signal from the PPU, reads the copy request
  from main memory, copies its share of the bytes with DMA through its local
  store, and reports back by writing a counter into main memory.

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from the
  use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely.
*/
#include <stdint.h>
#include <spu_mfcio.h>
#include <sys/spu_thread.h>

#define CHUNK      16384 /* the largest single DMA */
#define NUM_BUFS   4

/* Must match benchcopy.c */
typedef struct
{
    uint64_t src;
    uint64_t dst;
    uint32_t size;     /* a multiple of 128 */
    uint32_t threads;
    uint32_t pad[26];
} CopyRequest;

typedef struct
{
    uint32_t done;     /* the request number last finished */
    uint32_t pad[31];
} CopyDone;

static CopyRequest request __attribute__((aligned(128)));
static CopyDone done __attribute__((aligned(128)));
static uint8_t bufs[NUM_BUFS][CHUNK] __attribute__((aligned(128)));

static void Wait(unsigned int tag)
{
    mfc_write_tag_mask(1 << tag);
    mfc_read_tag_status_all();
}

static uint32_t ChunkSize(uint32_t offset)
{
    return (request.size - offset < CHUNK) ? request.size - offset : CHUNK;
}

static void Get(uint32_t chunk, unsigned int buf)
{
    const uint32_t offset = chunk * CHUNK;
    mfc_getf(bufs[buf], request.src + offset, ChunkSize(offset), buf, 0, 0);
}

int main(uint64_t request_ea, uint64_t done_ea, uint64_t index)
{
    for (;;) {
        const uint32_t number = spu_read_signal1();
        uint32_t chunks, first, last, i;

        if (number == 0) {
            break;
        }
        mfc_get(&request, request_ea, sizeof(request), 0, 0, 0);
        Wait(0);

        /* This thread's share: a contiguous run of chunks */
        chunks = (request.size + CHUNK - 1) / CHUNK;
        first = (uint32_t)(chunks * index / request.threads);
        last = (uint32_t)(chunks * (index + 1) / request.threads);

        /* Keep NUM_BUFS - 1 gets in flight; each buffer has its own tag, and
           a fenced get waits for the put from the same buffer before it */
        for (i = first; i < last && i < first + NUM_BUFS - 1; ++i) {
            Get(i, i % NUM_BUFS);
        }
        for (i = first; i < last; ++i) {
            const unsigned int buf = i % NUM_BUFS;
            const uint32_t offset = i * CHUNK;

            Wait(buf);
            mfc_put(bufs[buf], request.dst + offset, ChunkSize(offset), buf, 0, 0);
            if (i + NUM_BUFS - 1 < last) {
                Get(i + NUM_BUFS - 1, (i + NUM_BUFS - 1) % NUM_BUFS);
            }
        }
        for (i = 0; i < NUM_BUFS; ++i) {
            Wait(i);
        }

        done.done = number;
        mfc_put(&done, done_ea, sizeof(done), 0, 0, 0);
        Wait(0);
    }
    sys_spu_thread_exit(0);
    return 0;
}
