/*
  Experiment: what do the RSX scaled image (NV3089) blend operations do?

  libgcm's cellGcmSetTransferScaleSurface() always uses SRCCOPY, so this
  sends the scaler methods directly with each operation, then compares the
  destination with SDL's blend formulas. libgcm binds no beta objects, so
  whatever global factors the blend operations use are part of the question.
  Runs without SDL and without input; results go to the TTY.
*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <cell/gcm.h>
#include <sys/timer.h>

#define W 64
#define H 16
#define PITCH (W * 4)
#define IO_SIZE (1024 * 1024)
#define CMD_SIZE 0x10000

static CellGcmContextData *ctx;
static uint32_t ref_value;

static void Reserve(int n)
{
    if (ctx->current + n > ctx->end) {
        ctx->callback(ctx, n);
    }
}

/* Returns 0 once the RSX executed everything, -1 on a timeout */
static int Finish(void)
{
    CellGcmControl volatile *ctrl = cellGcmGetControlRegister();
    int i;

    cellGcmSetReferenceCommand(ctx, ++ref_value);
    cellGcmFlush(ctx);
    for (i = 0; i < 10000; ++i) {
        if (ctrl->ref == ref_value) {
            return 0;
        }
        sys_timer_usleep(100);
    }
    return -1;
}

static uint32_t SrcPixel(int x, int y)
{
    const uint32_t a = (uint32_t)(x * 255 / (W - 1));
    const uint32_t r = 0xF0, g = (uint32_t)(y * 16), b = 0x10;
    return (a << 24) | (r << 16) | (g << 8) | b;
}

#define DST_PIXEL 0xFF2040A0u

static int Channel(uint32_t p, int shift)
{
    return (int)((p >> shift) & 0xFF);
}

/* SDL_BLENDMODE_BLEND: dstRGB = srcRGB * srcA + dstRGB * (1 - srcA), dstA = srcA + dstA * (1 - srcA) */
static uint32_t ModelBlend(uint32_t s, uint32_t d)
{
    const int sa = Channel(s, 24);
    uint32_t out = 0;
    int shift;
    for (shift = 0; shift < 24; shift += 8) {
        const int c = (Channel(s, shift) * sa + Channel(d, shift) * (255 - sa)) / 255;
        out |= (uint32_t)c << shift;
    }
    out |= (uint32_t)(sa + Channel(d, 24) * (255 - sa) / 255) << 24;
    return out;
}

/* Premultiplied: dst = src + dst * (1 - srcA) */
static uint32_t ModelPremult(uint32_t s, uint32_t d)
{
    const int sa = Channel(s, 24);
    uint32_t out = 0;
    int shift;
    for (shift = 0; shift < 32; shift += 8) {
        int c = Channel(s, shift) + Channel(d, shift) * (255 - sa) / 255;
        if (c > 255) {
            c = 255;
        }
        out |= (uint32_t)c << shift;
    }
    return out;
}

static int MaxChannelError(uint32_t a, uint32_t b, int with_alpha)
{
    int shift, err = 0;
    for (shift = 0; shift < (with_alpha ? 32 : 24); shift += 8) {
        const int e = abs(Channel(a, shift) - Channel(b, shift));
        if (e > err) {
            err = e;
        }
    }
    return err;
}

int main(int argc, char *argv[])
{
    static const struct { uint32_t op; const char *name; } ops[] = {
        { CELL_GCM_TRANSFER_OPERATION_SRCCOPY, "SRCCOPY" },
        { CELL_GCM_TRANSFER_OPERATION_SRCCOPY_AND, "SRCCOPY_AND" },
        { CELL_GCM_TRANSFER_OPERATION_BLEND_AND, "BLEND_AND" },
        { CELL_GCM_TRANSFER_OPERATION_SRCCOPY_PREMULT, "SRCCOPY_PREMULT" },
        { CELL_GCM_TRANSFER_OPERATION_BLEND_PREMULT, "BLEND_PREMULT" },
    };
    void *io;
    uint8_t *mem;
    uint32_t *src, *dst;
    uint32_t mem_offset, src_offset, dst_offset;
    size_t i;
    int x, y;

    io = memalign(IO_SIZE, IO_SIZE);
    if (!io || cellGcmInit(CMD_SIZE, IO_SIZE, io) != CELL_OK) {
        printf("RSXTEST cellGcmInit failed\n");
        return 1;
    }
    ctx = gCellGcmCurrentContext;

    mem = (uint8_t *)memalign(IO_SIZE, IO_SIZE);
    if (!mem || cellGcmMapMainMemory(mem, IO_SIZE, &mem_offset) != CELL_OK) {
        printf("RSXTEST mapping failed\n");
        return 1;
    }
    src = (uint32_t *)mem;
    dst = (uint32_t *)(mem + 64 * 1024);
    src_offset = mem_offset;
    dst_offset = mem_offset + 64 * 1024;

    for (y = 0; y < H; ++y) {
        for (x = 0; x < W; ++x) {
            src[y * W + x] = SrcPixel(x, y);
        }
    }

    for (i = 0; i < sizeof(ops) / sizeof(ops[0]); ++i) {
        uint32_t *cmd;
        int kept = 0, kept_max_alpha = -1, copied_min_alpha = 256;

        /* Optional argument: the operations to run, as a string of indices into ops[] */
        if (argc > 1 && !strchr(argv[1], (int)('0' + i))) {
            continue;
        }
        int err_copy = 0, err_blend = 0, err_premult = 0, err_dst = 0;
        int err_blend_rgb = 0, err_premult_rgb = 0;

        for (x = 0; x < W * H; ++x) {
            dst[x] = DST_PIXEL;
        }
        __asm__ volatile("sync" : : : "memory");

        cellGcmSetTransferScaleMode(ctx, CELL_GCM_TRANSFER_MAIN_TO_MAIN, CELL_GCM_TRANSFER_SURFACE);
        Reserve(20);
        cmd = ctx->current;
        CELL_GCM_METHOD_SURFACE2D_SET_COLOR_FORMAT_PITCH_OFFSET(cmd, CELL_GCM_TRANSFER_SURFACE_FORMAT_A8R8G8B8, PITCH, dst_offset);
        CELL_GCM_METHOD_SCALE2D_SET_COLOR_OPERATION_CLIP_IMAGE_OUT_DS_DX_DT_DY(cmd,
            CELL_GCM_TRANSFER_CONVERSION_TRUNCATE, CELL_GCM_TRANSFER_SCALE_FORMAT_A8R8G8B8, ops[i].op,
            0, 0, W, H, 0, 0, W, H, 1 << 20, 1 << 20);
        CELL_GCM_METHOD_SCALE2D_IMAGE_IN(cmd, W, H, PITCH, CELL_GCM_TRANSFER_ORIGIN_CORNER,
            CELL_GCM_TRANSFER_INTERPOLATOR_ZOH, src_offset, 0, 0);
        ctx->current = cmd;

        if (Finish() < 0) {
            printf("RSXTEST %-16s TIMEOUT: the RSX didn't finish, stopping\n", ops[i].name);
            break;
        }

        for (x = 0; x < W * H; ++x) {
            const uint32_t s = src[x], d = dst[x];
            int e;
            e = MaxChannelError(d, s, 1); if (e > err_copy) err_copy = e;
            e = MaxChannelError(d, ModelBlend(s, DST_PIXEL), 1); if (e > err_blend) err_blend = e;
            e = MaxChannelError(d, ModelBlend(s, DST_PIXEL), 0); if (e > err_blend_rgb) err_blend_rgb = e;
            e = MaxChannelError(d, ModelPremult(s, DST_PIXEL), 1); if (e > err_premult) err_premult = e;
            e = MaxChannelError(d, ModelPremult(s, DST_PIXEL), 0); if (e > err_premult_rgb) err_premult_rgb = e;
            e = MaxChannelError(d, DST_PIXEL, 1); if (e > err_dst) err_dst = e;
            if (d == DST_PIXEL) {
                ++kept;
                if (Channel(s, 24) > kept_max_alpha) kept_max_alpha = Channel(s, 24);
            } else if (d == s && Channel(s, 24) < copied_min_alpha) {
                copied_min_alpha = Channel(s, 24);
            }
        }
        printf("RSXTEST %-16s %d of %d pixels left unchanged (highest source alpha among them %d), lowest alpha copied exactly %d\n",
               ops[i].name, kept, W * H, kept_max_alpha, copied_min_alpha);
        printf("RSXTEST %-16s max channel error vs: copy %3d, unchanged %3d, SDL blend %3d (rgb %3d), premultiplied %3d (rgb %3d)\n",
               ops[i].name, err_copy, err_dst, err_blend, err_blend_rgb, err_premult, err_premult_rgb);
        printf("RSXTEST %-16s samples (src -> dst): a=0 %08x->%08x  a=%02x %08x->%08x  a=%02x %08x->%08x  a=ff %08x->%08x\n",
               ops[i].name,
               src[0], dst[0],
               Channel(src[21], 24), src[21], dst[21],
               Channel(src[42], 24), src[42], dst[42],
               src[W - 1], dst[W - 1]);
    }

    printf("RSXTEST done\n");
    return 0;
}
