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

/* PS3 RSX render driver.

   Everything is drawn by the RSX with the shaders in shaders/SDL_ps3_shaders.cg,
   like the OpenGL ES 2 renderer: points, lines, triangles, and quads for
   rectangles and copies. Consecutive draws with the same state are merged
   into one.

   - The back buffer is one of the two display buffers in RSX local memory,
     and presenting flips to it. Smaller windows are centered on the screen.
   - Textures live in RSX local memory, or in mapped main memory once that's
     full, and can be render targets.
   - The RSX reads textures in all of SDL's 32 and 16 bit formats directly,
     with its texture remap putting the channels in order, so updates aren't
     converted. Render targets are always ARGB8888 (or RGB888); updates of
     render targets in the other formats the RSX reads are drawn into them
     by the RSX, as textures in their own format. The formats the RSX can't
     read (24 bit, RGB332, ARGB2101010) are kept as ARGB8888, and updates
     are drawn into them too, their bytes decoded by fragment programs
     (PS3_DrawIntoTexture()); swizzled, if their sides are powers of two.
   - Pixels read back in another format are drawn by the RSX into main
     memory in that format, packed by fragment programs, and copied out by
     the SPUs (PS3_ReadPixelsWithRSX()). SDL_PS3convert.c says how each
     format is laid out, padding bytes as SDL_ConvertPixels() leaves them,
     and converts with VMX what the RSX can't.
   - The RSX hangs drawing into a surface a pixel wide, so it's told pitch
     surfaces are at least 16 wide (PS3_SetSurfaceTo()).
   - YUV textures keep each plane as the RSX reads it, and the fragment
     program converts to RGB while drawing. Packed 4:2:2 formats are read as
     two textures on the same memory: one with a Y for each pixel, and one
     with half as many pixels, each with the U and V of two.
   - The display buffers and render targets are put in tiled memory while
     the RSX has tile regions left; it draws into tiled memory much faster.
     The tiling is invisible to everything but the RSX's memory layout.
   - Vertices and texture updates go through a streaming buffer in main memory
     mapped for the RSX. Texture updates are copied into the texture by the
     RSX, in order with the drawing, so the CPU never waits for the RSX to stop
     using a texture. Locked textures have a staging buffer in main memory.
   - Large texture updates are copied into the streaming buffer by SPUs
     (SDL_HINT_PS3_RENDER_SPUS), whose DMA is several times faster than the
     CPU. They're SPURS tasks, one per SPU, in SDL's SPURS instance for
     rendering, which is shared with audio if SDL_HINT_PS3_SPURS_SHARED says
     so. The SPU program is spu/SDL_ps3_spucopy.spu.c. For large copies the
     CPU sleeps while it waits, woken by a SPURS event flag the tasks set,
     so the game's other threads can run; for smaller ones it spins, as
     sleeping and waking up costs more than that, but at most for 50
     microseconds before sleeping between looks (PS3_PauseForSPU()).
   - The RSX writes a fence value into a label after each batch of commands;
     memory it may still be using (streaming buffer space, destroyed textures)
     is reused once it passed the fence that follows the last use.
   - The CPU reads RSX local memory very slowly, so reading pixels makes the
     RSX copy them to main memory first. */

#include "SDL_hints.h"
#include "SDL_timer.h"
#include "../SDL_sysrender.h"
#include "../../video/SDL_sysvideo.h"
#include "../../video/ps3/SDL_PS3_heap.h"
#include "../../video/ps3/SDL_PS3_mm.h"
#include "../../video/ps3/SDL_PS3video.h"
#include "../../video/ps3/SDL_PS3modes_c.h"
#include "../../core/ps3/SDL_ps3spurs.h"

#include <cell/gcm.h>
#include <ppu_intrinsics.h>
#include <stddef.h>
#include <stdlib.h>
#include <sys/timer.h>

#include "SDL_PS3convert.h"
#include "SDL_shaders_ps3_compiled.h"
#include "SDL_spu_ps3_compiled.h"

#define PS3_NUM_SCREENS      2
#define PS3_MAX_TEXTURE_SIZE 4096

/* Main memory is mapped for the RSX in 1 MB pages, so it's set aside in pools */
#define PS3_IO_PAGE_SIZE  (1024 * 1024)
#define PS3_POOL_SIZE     (16 * 1024 * 1024)
#define PS3_POOL_OVERHEAD 4096 /* heap bookkeeping */

/* Streaming buffer for vertices and texture updates */
#define PS3_STREAM_SIZE      (8 * 1024 * 1024)
#define PS3_STREAM_ALIGN     128
#define PS3_STREAM_MAX_MARKS 64

/* RSX labels the renderer uses; 0-63 belong to the system */
#define PS3_LABEL_FENCE   200
#define PS3_LABEL_BARRIER 201

/* Texture memory alignment and pitch alignment the RSX needs */
#define PS3_TEXTURE_ALIGN 128
#define PS3_PITCH_ALIGN   64

#define PS3_NO_TILE (-1)

/* SPUs copying texture updates */
#define PS3_MAX_SPUS         6
#define PS3_SPU_TASK_PRIORITY 3          /* SPURS priority (1-15), after audio's */
#define PS3_SPU_YIELD_PIECES 16          /* copy pieces between offers to give way */
#define PS3_SPU_STACK        (16 * 1024) /* must match the SPU program */
#define PS3_SPU_START_WAIT   1000        /* ms for the tasks to answer when started */
#define PS3_SPU_MIN_COPY     (64 * 1024) /* smaller copies are quicker on the CPU */
#define PS3_SPU_SLEEP_COPY   (128 * 1024) /* bytes from which the CPU sleeps while waiting */

/* The YUV shaders come in the order of SDL_YUV_CONVERSION_MODE */
typedef enum
{
    PS3_SHADER_SOLID,
    PS3_SHADER_TEXTURE,
    PS3_SHADER_YUV3_JPEG, /* Y, U and V planes */
    PS3_SHADER_YUV3_BT601,
    PS3_SHADER_YUV3_BT709,
    PS3_SHADER_YUV2_JPEG, /* a Y plane, and U and V together */
    PS3_SHADER_YUV2_BT601,
    PS3_SHADER_YUV2_BT709,
    PS3_SHADER_RGB24, /* formats the RSX can't read, decoded from their bytes */
    PS3_SHADER_BGR24,
    PS3_SHADER_RGB332,
    PS3_SHADER_ARGB2101010,
    PS3_SHADER_PACK16_0565, /* pixels read back in other formats, by their fields */
    PS3_SHADER_PACK16_1555,
    PS3_SHADER_PACK16_5551,
    PS3_SHADER_PACK16_4444,
    PS3_SHADER_PACK8_0332,
    PS3_SHADER_PACK_ARGB2101010,
    PS3_SHADER_PACK24,
    PS3_NUM_SHADERS
} PS3_Shader;

/* Every queued vertex has this layout, so the vertex buffer is one array */
typedef struct
{
    float x, y;
    SDL_Color color;
    float u, v;
} PS3_Vertex;

/* Shared with the SPU program, which reads the request and writes 'done' */
typedef struct
{
    Uint64 src;
    Uint64 dst;
    Uint32 src_pitch;
    Uint32 dst_pitch;
    Uint32 row_bytes; /* dst and dst_pitch are multiples of 16 */
    Uint32 rows;
    Uint32 threads;
    Uint32 number; /* reported back when done */
    Uint32 quit;
    Uint32 yield_pieces; /* how often to give way to other work, 0 for never */
    Uint64 wake; /* event flag each task sets its bit in when done, or 0 */
    Uint32 pad[18];
} PS3_SPUCopyRequest;

typedef struct
{
    volatile Uint32 done; /* the number of the request last finished */
    Uint32 pad[31];
} PS3_SPUCopyDone;

typedef struct
{
    PS3_SPUCopyRequest request;
    PS3_SPUCopyDone done[PS3_MAX_SPUS];
} PS3_SPUShared;

/* The SPU program reads and writes them whole */
SDL_COMPILE_TIME_ASSERT(PS3_SPUCopyRequest_size, sizeof(PS3_SPUCopyRequest) == 128);
SDL_COMPILE_TIME_ASSERT(PS3_SPUCopyDone_size, sizeof(PS3_SPUCopyDone) == 128);

typedef struct PS3_MemoryPool
{
    heap_cntrl heap;
    void *base;
    Uint32 size;
    struct PS3_MemoryPool *next;
} PS3_MemoryPool;

/* Memory to free once the RSX passed a fence */
typedef struct PS3_PendingFree
{
    void *ptr;
    SDL_bool local; /* RSX local memory, or a main memory pool */
    Uint32 fence;
    struct PS3_PendingFree *next;
} PS3_PendingFree;

/* The streaming buffer before 'end' is free once the RSX passed 'fence' */
typedef struct
{
    Uint64 end;
    Uint32 fence;
} PS3_StreamMark;

/* How the RSX reads a texture format. The RSX reads 32 bit texels as A, R,
   G and B channels in memory order; 'from' says which of those each output
   channel comes from. */
typedef struct
{
    Uint32 format;
    Uint8 gcm_format;
    Uint8 bytes_per_pixel;
    Uint8 from_a, from_r, from_g, from_b;
    SDL_bool opaque; /* alpha is always one */
} PS3_TextureFormat;

#define PS3_ARGB CELL_GCM_TEXTURE_REMAP_FROM_A, CELL_GCM_TEXTURE_REMAP_FROM_R, CELL_GCM_TEXTURE_REMAP_FROM_G, CELL_GCM_TEXTURE_REMAP_FROM_B
/* A, B, G, R in the texel */
#define PS3_ABGR CELL_GCM_TEXTURE_REMAP_FROM_A, CELL_GCM_TEXTURE_REMAP_FROM_B, CELL_GCM_TEXTURE_REMAP_FROM_G, CELL_GCM_TEXTURE_REMAP_FROM_R
/* R, G, B, A in the texel */
#define PS3_RGBA CELL_GCM_TEXTURE_REMAP_FROM_B, CELL_GCM_TEXTURE_REMAP_FROM_A, CELL_GCM_TEXTURE_REMAP_FROM_R, CELL_GCM_TEXTURE_REMAP_FROM_G
/* B, G, R, A in the texel */
#define PS3_BGRA CELL_GCM_TEXTURE_REMAP_FROM_B, CELL_GCM_TEXTURE_REMAP_FROM_G, CELL_GCM_TEXTURE_REMAP_FROM_R, CELL_GCM_TEXTURE_REMAP_FROM_A

/* ARGB8888 and RGB888 come first: SDL falls back on the first with or without alpha */
static const PS3_TextureFormat PS3_TextureFormats[] = {
    { SDL_PIXELFORMAT_ARGB8888, CELL_GCM_TEXTURE_A8R8G8B8, 4, PS3_ARGB, SDL_FALSE },
    { SDL_PIXELFORMAT_RGB888, CELL_GCM_TEXTURE_A8R8G8B8, 4, PS3_ARGB, SDL_TRUE },
    /* A, B, G, R in memory */
    { SDL_PIXELFORMAT_ABGR8888, CELL_GCM_TEXTURE_A8R8G8B8, 4,
      CELL_GCM_TEXTURE_REMAP_FROM_A, CELL_GCM_TEXTURE_REMAP_FROM_B, CELL_GCM_TEXTURE_REMAP_FROM_G, CELL_GCM_TEXTURE_REMAP_FROM_R, SDL_FALSE },
    { SDL_PIXELFORMAT_BGR888, CELL_GCM_TEXTURE_A8R8G8B8, 4,
      CELL_GCM_TEXTURE_REMAP_FROM_A, CELL_GCM_TEXTURE_REMAP_FROM_B, CELL_GCM_TEXTURE_REMAP_FROM_G, CELL_GCM_TEXTURE_REMAP_FROM_R, SDL_TRUE },
    /* R, G, B, A in memory */
    { SDL_PIXELFORMAT_RGBA8888, CELL_GCM_TEXTURE_A8R8G8B8, 4,
      CELL_GCM_TEXTURE_REMAP_FROM_B, CELL_GCM_TEXTURE_REMAP_FROM_A, CELL_GCM_TEXTURE_REMAP_FROM_R, CELL_GCM_TEXTURE_REMAP_FROM_G, SDL_FALSE },
    /* B, G, R, A in memory */
    { SDL_PIXELFORMAT_BGRA8888, CELL_GCM_TEXTURE_A8R8G8B8, 4,
      CELL_GCM_TEXTURE_REMAP_FROM_B, CELL_GCM_TEXTURE_REMAP_FROM_G, CELL_GCM_TEXTURE_REMAP_FROM_R, CELL_GCM_TEXTURE_REMAP_FROM_A, SDL_FALSE },
    { SDL_PIXELFORMAT_RGB565, CELL_GCM_TEXTURE_R5G6B5, 2, PS3_ARGB, SDL_TRUE },
    { SDL_PIXELFORMAT_ARGB1555, CELL_GCM_TEXTURE_A1R5G5B5, 2, PS3_ARGB, SDL_FALSE },
    { SDL_PIXELFORMAT_RGB555, CELL_GCM_TEXTURE_A1R5G5B5, 2, PS3_ARGB, SDL_TRUE },
    { SDL_PIXELFORMAT_ARGB4444, CELL_GCM_TEXTURE_A4R4G4B4, 2, PS3_ARGB, SDL_FALSE },
    /* Not in the renderer's info, which holds only 16 formats: SDL learns of
       them from PS3_SupportsTextureFormat() */
    { SDL_PIXELFORMAT_RGBX8888, CELL_GCM_TEXTURE_A8R8G8B8, 4, PS3_RGBA, SDL_TRUE },
    { SDL_PIXELFORMAT_BGRX8888, CELL_GCM_TEXTURE_A8R8G8B8, 4, PS3_BGRA, SDL_TRUE },
    { SDL_PIXELFORMAT_RGB444, CELL_GCM_TEXTURE_A4R4G4B4, 2, PS3_ARGB, SDL_TRUE },
    /* The 16 bit texels hold the channels in the same places as the 32 bit
       ones above, so the same remaps put them in order */
    { SDL_PIXELFORMAT_BGR565, CELL_GCM_TEXTURE_R5G6B5, 2, PS3_ABGR, SDL_TRUE },
    { SDL_PIXELFORMAT_BGR555, CELL_GCM_TEXTURE_A1R5G5B5, 2, PS3_ABGR, SDL_TRUE },
    { SDL_PIXELFORMAT_ABGR1555, CELL_GCM_TEXTURE_A1R5G5B5, 2, PS3_ABGR, SDL_FALSE },
    { SDL_PIXELFORMAT_RGBA5551, CELL_GCM_TEXTURE_R5G5B5A1, 2, PS3_ARGB, SDL_FALSE },
    { SDL_PIXELFORMAT_BGRA5551, CELL_GCM_TEXTURE_R5G5B5A1, 2, PS3_ABGR, SDL_FALSE },
    { SDL_PIXELFORMAT_BGR444, CELL_GCM_TEXTURE_A4R4G4B4, 2, PS3_ABGR, SDL_TRUE },
    { SDL_PIXELFORMAT_ABGR4444, CELL_GCM_TEXTURE_A4R4G4B4, 2, PS3_ABGR, SDL_FALSE },
    { SDL_PIXELFORMAT_RGBA4444, CELL_GCM_TEXTURE_A4R4G4B4, 2, PS3_RGBA, SDL_FALSE },
    { SDL_PIXELFORMAT_BGRA4444, CELL_GCM_TEXTURE_A4R4G4B4, 2, PS3_BGRA, SDL_FALSE }
};

static const PS3_TextureFormat *PS3_GetTextureFormat(Uint32 format)
{
    int i;

    for (i = 0; i < (int)SDL_arraysize(PS3_TextureFormats); ++i) {
        if (PS3_TextureFormats[i].format == format) {
            return &PS3_TextureFormats[i];
        }
    }
    return NULL;
}

/* YUV formats. A plane is 1 << x_shift pixels wide and 1 << y_shift pixels
   high per unit, of unit_bytes each; a view is a texture reading a plane,
   1 << x_shift pixels per texel. The RSX reads the byte of 8 bit texels as
   B, and the bytes of 16 bit texels as G and B. */
#define PS3_MAX_PLANES 3

typedef struct
{
    Uint8 x_shift, y_shift, unit_bytes;
} PS3_YUVPlane;

typedef struct
{
    Uint8 plane, gcm_format, x_shift;
    Uint8 from_x, from_y; /* where the first two channels the shader reads come from */
} PS3_YUVView;

typedef struct
{
    Uint32 format;
    int num_planes;
    PS3_YUVPlane planes[PS3_MAX_PLANES];
    int num_views;
    PS3_YUVView views[PS3_MAX_PLANES];
} PS3_YUVFormat;

#define PS3_BYTE   CELL_GCM_TEXTURE_REMAP_FROM_B /* of 8 bit texels */
#define PS3_BYTE0  CELL_GCM_TEXTURE_REMAP_FROM_G /* of 16 bit texels */
#define PS3_BYTE1  CELL_GCM_TEXTURE_REMAP_FROM_B
#define PS3_Y_VIEW { 0, CELL_GCM_TEXTURE_B8, 0, PS3_BYTE, PS3_BYTE }
#define PS3_PLANAR_420 { { 0, 0, 1 }, { 1, 1, 1 }, { 1, 1, 1 } }
#define PS3_NV_420     { { 0, 0, 1 }, { 1, 1, 2 } }
#define PS3_PACKED_422 { { 1, 0, 4 } }

/* The planes are in the order SDL lays them out in */
static const PS3_YUVFormat PS3_YUVFormats[] = {
    { SDL_PIXELFORMAT_IYUV, 3, PS3_PLANAR_420, 3,
      { PS3_Y_VIEW, { 1, CELL_GCM_TEXTURE_B8, 1, PS3_BYTE, PS3_BYTE }, { 2, CELL_GCM_TEXTURE_B8, 1, PS3_BYTE, PS3_BYTE } } },
    { SDL_PIXELFORMAT_YV12, 3, PS3_PLANAR_420, 3,
      { PS3_Y_VIEW, { 2, CELL_GCM_TEXTURE_B8, 1, PS3_BYTE, PS3_BYTE }, { 1, CELL_GCM_TEXTURE_B8, 1, PS3_BYTE, PS3_BYTE } } },
    { SDL_PIXELFORMAT_NV12, 2, PS3_NV_420, 2,
      { PS3_Y_VIEW, { 1, CELL_GCM_TEXTURE_G8B8, 1, PS3_BYTE0, PS3_BYTE1 } } },
    { SDL_PIXELFORMAT_NV21, 2, PS3_NV_420, 2,
      { PS3_Y_VIEW, { 1, CELL_GCM_TEXTURE_G8B8, 1, PS3_BYTE1, PS3_BYTE0 } } },
    /* Y0 U Y1 V */
    { SDL_PIXELFORMAT_YUY2, 1, PS3_PACKED_422, 2,
      { { 0, CELL_GCM_TEXTURE_G8B8, 0, PS3_BYTE0, PS3_BYTE0 },
        { 0, CELL_GCM_TEXTURE_A8R8G8B8, 1, CELL_GCM_TEXTURE_REMAP_FROM_R, CELL_GCM_TEXTURE_REMAP_FROM_B } } },
    /* U Y0 V Y1 */
    { SDL_PIXELFORMAT_UYVY, 1, PS3_PACKED_422, 2,
      { { 0, CELL_GCM_TEXTURE_G8B8, 0, PS3_BYTE1, PS3_BYTE1 },
        { 0, CELL_GCM_TEXTURE_A8R8G8B8, 1, CELL_GCM_TEXTURE_REMAP_FROM_A, CELL_GCM_TEXTURE_REMAP_FROM_G } } },
    /* Y0 V Y1 U; not in the renderer's info (see PS3_SupportsTextureFormat()) */
    { SDL_PIXELFORMAT_YVYU, 1, PS3_PACKED_422, 2,
      { { 0, CELL_GCM_TEXTURE_G8B8, 0, PS3_BYTE0, PS3_BYTE0 },
        { 0, CELL_GCM_TEXTURE_A8R8G8B8, 1, CELL_GCM_TEXTURE_REMAP_FROM_B, CELL_GCM_TEXTURE_REMAP_FROM_R } } }
};

static const PS3_YUVFormat *PS3_GetYUVFormat(Uint32 format)
{
    int i;

    for (i = 0; i < (int)SDL_arraysize(PS3_YUVFormats); ++i) {
        if (PS3_YUVFormats[i].format == format) {
            return &PS3_YUVFormats[i];
        }
    }
    return NULL;
}

/* SDL3-MERGE: uses SupportsTextureFormat, an SDL2_PS3 fork addition to
   SDL_Renderer (SDL_sysrender.h). Remove it before merging SDL3: SDL3's
   renderers add each format with SDL_AddSupportedTextureFormat(), with no
   limit, so add all of PS3_TextureFormats and PS3_YUVFormats, and the formats
   PS3_CanConvertFormat() accepts, that way (SDL3 renames some: RGB444 is
   XRGB4444, for one). See "Merging SDL3" in CLAUDE.md and README.PS3.
   SDL2's SDL_RendererInfo holds only 16 formats, so the others are reported
   here instead: the RSX reads RGBX8888, BGRX8888, YVYU and the 16 bit formats
   as directly as the listed ones, and the renderer converts the rest
   (24 bit, RGB332, ARGB2101010) faster than SDL would. Without this, SDL
   would convert every update of them with SDL_ConvertPixels(). */
static SDL_bool PS3_SupportsTextureFormat(SDL_Renderer *renderer, Uint32 format)
{
    return (PS3_GetTextureFormat(format) || PS3_GetYUVFormat(format) || PS3_CanConvertFormat(format)) ? SDL_TRUE : SDL_FALSE;
}

/* Where a plane of a YUV texture is */
typedef struct
{
    Uint32 offset; /* from the start of the texture's memory */
    Uint32 pitch;
} PS3_PlaneData;

typedef struct
{
    void *pixels;   /* in RSX local memory, or main memory if that's full */
    Uint8 location; /* CELL_GCM_LOCATION_LOCAL or CELL_GCM_LOCATION_MAIN */
    int tile;       /* tile region covering the pixels, or PS3_NO_TILE */
    Uint32 offset;  /* RSX offset of the pixels */
    Uint32 pitch;   /* 0 when swizzled */
    SDL_bool swizzled; /* texels in the RSX's swizzled order, not row by row */
    int w, h;
    Uint32 bytes_per_pixel;
    Uint32 storage_format; /* ARGB8888 or RGB888 for render targets, else the texture's */
    CellGcmTexture gcm;
    const PS3_YUVFormat *yuv; /* NULL for RGB textures */
    PS3_PlaneData planes[PS3_MAX_PLANES];
    CellGcmTexture views[PS3_MAX_PLANES];
    void *staging;  /* main memory buffer for locking, allocated on first lock; for
                       YUV textures it's ordinary memory in SDL's layout */
    Uint32 staging_offset;
    Uint32 staging_fence; /* the RSX is done reading the staging buffer after this fence */
    SDL_Rect locked_rect;
} PS3_TextureData;

typedef struct
{
    SDL_Texture *target;
    SDL_bool surface_dirty;
    SDL_Rect viewport;
    SDL_bool viewport_dirty;
    SDL_bool cliprect_enabled;
    SDL_Rect cliprect;
    SDL_bool scissor_dirty;
    SDL_bool scissor_empty;
    SDL_bool blend_valid;
    SDL_BlendMode blend;
    int shader;               /* -1 when unknown */
    SDL_Texture *texture;     /* bound texture */
    SDL_ScaleMode scale_mode; /* filtering of the bound texture */
} PS3_DrawState;

typedef struct
{
    CellGcmContextData *context;

    void *screen_pixels[PS3_NUM_SCREENS]; /* display buffers, in RSX local memory */
    int screen_tiles[PS3_NUM_SCREENS];
    Uint32 screen_offsets[PS3_NUM_SCREENS];
    Uint32 screen_pitch;
    int screen_w, screen_h;
    int current_screen;
    SDL_bool first_flip;
    SDL_Rect output; /* area of the screen the window covers */

    CGprogram vertex_program;
    void *vertex_ucode;
    CGparameter transform_param;
    Uint8 position_index, color_index, texcoord_index;
    CGprogram fragment_programs[PS3_NUM_SHADERS];
    void *fragment_ucode[PS3_NUM_SHADERS]; /* in RSX local memory */
    Uint32 fragment_offsets[PS3_NUM_SHADERS];

    PS3_MemoryPool *pools;
    PS3_PendingFree *pending_free;
    Uint32 free_tiles; /* bit mask of the tile regions the renderer can use */

    Uint8 *stream;
    Uint32 stream_offset;
    Uint64 stream_head; /* total bytes allocated */
    Uint64 stream_tail; /* everything before this is free */
    PS3_StreamMark stream_marks[PS3_STREAM_MAX_MARKS];
    int stream_first_mark, stream_num_marks;

    Uint32 vertices_offset; /* RSX offset of the current batch's vertices */
    SDL_bool vertices_valid;  /* the vertex arrays point at them */

    volatile Uint32 *fence_label;
    Uint32 fence_emitted; /* last fence value sent to the RSX */
    Uint32 barrier_value;
    SDL_bool need_barrier;      /* the RSX must finish writing before the next draw reads */
    SDL_bool drawn_since_barrier;

    SDL_bool use_spus;     /* SPUs copy texture updates */
    CellSpurs *spurs;
    PS3_SPURSTasks *spu_tasks;
    PS3_SPUShared *spu_shared;
    CellSpursEventFlag *spu_flag; /* NULL if the CPU looks every so often instead */
    Uint32 spu_request;    /* number of the last request */

    PS3_DrawState drawstate;
} PS3_RenderData;

static void PS3_ResetState(PS3_RenderData *data);

/* Fences */

static SDL_bool PS3_FencePassed(PS3_RenderData *data, Uint32 fence)
{
    return ((Sint32)(*data->fence_label - fence) >= 0) ? SDL_TRUE : SDL_FALSE;
}

static void PS3_PushStreamMark(PS3_RenderData *data, Uint32 fence);

/* Sends a fence; the RSX writes it once it has finished everything before it */
static Uint32 PS3_EmitFence(PS3_RenderData *data)
{
    const Uint32 fence = ++data->fence_emitted;

    cellGcmSetWriteBackEndLabel(data->context, PS3_LABEL_FENCE, fence);
    PS3_PushStreamMark(data, fence);
    return fence;
}

static void PS3_WaitFence(PS3_RenderData *data, Uint32 fence)
{
    if ((Sint32)(fence - data->fence_emitted) > 0) {
        fence = PS3_EmitFence(data);
    }
    if (!PS3_FencePassed(data, fence)) {
        cellGcmFlush(data->context);
        while (!PS3_FencePassed(data, fence)) {
            sys_timer_usleep(30);
        }
    }
}

/* The fence that will follow the commands queued so far */
static Uint32 PS3_NextFence(PS3_RenderData *data)
{
    return data->fence_emitted + 1;
}

/* Waits until the RSX finished everything queued */
static void PS3_WaitIdle(PS3_RenderData *data)
{
    PS3_WaitFence(data, PS3_EmitFence(data));
}

/* Makes the RSX finish what it's drawing before going on */
static void PS3_Barrier(PS3_RenderData *data)
{
    ++data->barrier_value;
    cellGcmSetWriteBackEndLabel(data->context, PS3_LABEL_BARRIER, data->barrier_value);
    cellGcmSetWaitLabel(data->context, PS3_LABEL_BARRIER, data->barrier_value);
    data->drawn_since_barrier = SDL_FALSE;
}

/* Main memory the RSX can access */

static PS3_MemoryPool *PS3_CreatePool(Uint32 min_size)
{
    PS3_MemoryPool *pool;
    Uint32 offset;
    Uint32 size = SDL_max(PS3_POOL_SIZE, min_size + PS3_POOL_OVERHEAD);

    size = (size + PS3_IO_PAGE_SIZE - 1) & ~(PS3_IO_PAGE_SIZE - 1);

    pool = (PS3_MemoryPool *)SDL_calloc(1, sizeof(*pool));
    if (!pool) {
        return NULL;
    }
    pool->base = memalign(PS3_IO_PAGE_SIZE, size);
    if (!pool->base) {
        SDL_free(pool);
        return NULL;
    }
    if (cellGcmMapMainMemory(pool->base, size, &offset) != CELL_OK) {
        free(pool->base);
        SDL_free(pool);
        return NULL;
    }
    pool->size = size;
    heapInit(&pool->heap, pool->base, size);
    return pool;
}

static void *PS3_AllocIOMemory(PS3_RenderData *data, Uint32 size)
{
    PS3_MemoryPool *pool;
    void *ptr;

    for (pool = data->pools; pool; pool = pool->next) {
        ptr = heapAllocateAligned(&pool->heap, size, PS3_TEXTURE_ALIGN);
        if (ptr) {
            return ptr;
        }
    }

    pool = PS3_CreatePool(size);
    if (!pool) {
        return NULL;
    }
    pool->next = data->pools;
    data->pools = pool;
    return heapAllocateAligned(&pool->heap, size, PS3_TEXTURE_ALIGN);
}

static void PS3_FreeIOMemory(PS3_RenderData *data, void *ptr)
{
    PS3_MemoryPool *pool;

    for (pool = data->pools; pool; pool = pool->next) {
        if ((Uint8 *)ptr >= (Uint8 *)pool->base && (Uint8 *)ptr < (Uint8 *)pool->base + pool->size) {
            heapFree(&pool->heap, ptr);
            return;
        }
    }
}

static void PS3_DestroyPools(PS3_RenderData *data)
{
    while (data->pools) {
        PS3_MemoryPool *pool = data->pools;
        data->pools = pool->next;
        cellGcmUnmapEaIoAddress(pool->base);
        free(pool->base);
        SDL_free(pool);
    }
}

/* Frees memory the RSX doesn't use; the RSX must be idle if it's tiled */
static void PS3_FreeMemoryNow(PS3_RenderData *data, void *ptr, SDL_bool local, int tile)
{
    if (tile != PS3_NO_TILE) {
        cellGcmUnbindTile((Uint8)tile);
        data->free_tiles |= 1U << tile;
    }
    if (local) {
        rsxFree(ptr);
    } else {
        PS3_FreeIOMemory(data, ptr);
    }
}

/* Frees memory once the RSX is done with the commands queued so far */
static void PS3_FreeMemoryLater(PS3_RenderData *data, void *ptr, SDL_bool local)
{
    PS3_PendingFree *entry = (PS3_PendingFree *)SDL_malloc(sizeof(*entry));

    if (!entry) {
        PS3_WaitFence(data, PS3_NextFence(data));
        PS3_FreeMemoryNow(data, ptr, local, PS3_NO_TILE);
        return;
    }
    entry->ptr = ptr;
    entry->local = local;
    entry->fence = PS3_NextFence(data);
    entry->next = data->pending_free;
    data->pending_free = entry;
}

static void PS3_FreePendingMemory(PS3_RenderData *data, SDL_bool all)
{
    PS3_PendingFree **link = &data->pending_free;

    while (*link) {
        PS3_PendingFree *entry = *link;
        if (all || PS3_FencePassed(data, entry->fence)) {
            *link = entry->next;
            PS3_FreeMemoryNow(data, entry->ptr, entry->local, PS3_NO_TILE);
            SDL_free(entry);
        } else {
            link = &entry->next;
        }
    }
}

/* Tile regions the renderer may use: those nobody else set up */
static Uint32 PS3_GetFreeTiles(void)
{
    const CellGcmTileInfo *info = cellGcmGetTileInfo();
    Uint32 mask = 0;
    int i;

    for (i = 0; i < CELL_GCM_MAX_TILE_INDEX; ++i) {
        if (!info || (info[i].tile & 3) == 0) { /* the low bits are the location, 0 when unused */
            mask |= 1U << i;
        }
    }
    return mask;
}

/* Allocates RSX local memory for an image the RSX draws into, tiled if there
   is a tile region left. Returns the pitch to use and the tile region.
   Setting up a tile region waits for the RSX to finish what it's doing. */
static void *PS3_AllocSurfaceMemory(PS3_RenderData *data, Uint32 row_bytes, Uint32 height, SDL_bool tiled, Uint32 *pitch, int *tile)
{
    const Uint32 tiled_pitch = cellGcmGetTiledPitchSize(row_bytes);
    void *ptr;

    *tile = PS3_NO_TILE;
    if (tiled && tiled_pitch && data->free_tiles) {
        const Uint32 rows = (height + CELL_GCM_TILE_LOCAL_ALIGN_HEIGHT - 1) & ~(CELL_GCM_TILE_LOCAL_ALIGN_HEIGHT - 1);
        const Uint32 size = (tiled_pitch * rows + CELL_GCM_TILE_ALIGN_SIZE - 1) & ~(CELL_GCM_TILE_ALIGN_SIZE - 1);
        int index = 0;
        Uint32 offset;

        while (!(data->free_tiles & (1U << index))) {
            ++index;
        }
        ptr = rsxMemalign(CELL_GCM_TILE_ALIGN_OFFSET, size);
        if (ptr) {
            PS3_WaitIdle(data); /* tile regions may only change while the RSX is idle */
            if (cellGcmAddressToOffset(ptr, &offset) == CELL_OK &&
                cellGcmSetTileInfo((Uint8)index, CELL_GCM_LOCATION_LOCAL, offset, size, tiled_pitch,
                                   CELL_GCM_COMPMODE_DISABLED, 0, 0) == CELL_OK &&
                cellGcmBindTile((Uint8)index) == CELL_OK) {
                data->free_tiles &= ~(1U << index);
                *tile = index;
                *pitch = tiled_pitch;
                return ptr;
            }
            rsxFree(ptr);
        }
    }

    /* Linear memory */
    *pitch = (row_bytes + PS3_PITCH_ALIGN - 1) & ~(PS3_PITCH_ALIGN - 1);
    return rsxMemalign(PS3_TEXTURE_ALIGN, *pitch * height);
}

/* Streaming buffer */

static void PS3_PushStreamMark(PS3_RenderData *data, Uint32 fence)
{
    PS3_StreamMark *mark;

    if (data->stream_num_marks > 0) {
        mark = &data->stream_marks[(data->stream_first_mark + data->stream_num_marks - 1) % PS3_STREAM_MAX_MARKS];
        if (mark->end == data->stream_head) {
            mark->fence = fence; /* nothing new since the last mark */
            return;
        }
    } else if (data->stream_tail == data->stream_head) {
        return; /* nothing in use */
    }

    if (data->stream_num_marks == PS3_STREAM_MAX_MARKS) {
        /* Make room by waiting for the oldest mark */
        mark = &data->stream_marks[data->stream_first_mark];
        while (!PS3_FencePassed(data, mark->fence)) {
            cellGcmFlush(data->context);
            sys_timer_usleep(30);
        }
        data->stream_tail = mark->end;
        data->stream_first_mark = (data->stream_first_mark + 1) % PS3_STREAM_MAX_MARKS;
        --data->stream_num_marks;
    }

    mark = &data->stream_marks[(data->stream_first_mark + data->stream_num_marks) % PS3_STREAM_MAX_MARKS];
    mark->end = data->stream_head;
    mark->fence = fence;
    ++data->stream_num_marks;
}

static void PS3_ReclaimStream(PS3_RenderData *data, SDL_bool wait)
{
    while (data->stream_num_marks > 0) {
        PS3_StreamMark *mark = &data->stream_marks[data->stream_first_mark];
        if (!PS3_FencePassed(data, mark->fence)) {
            if (!wait) {
                break;
            }
            PS3_WaitFence(data, mark->fence);
            wait = SDL_FALSE; /* one mark at a time */
        }
        data->stream_tail = mark->end;
        data->stream_first_mark = (data->stream_first_mark + 1) % PS3_STREAM_MAX_MARKS;
        --data->stream_num_marks;
    }
}

/* Allocates streaming buffer space the RSX reads with the commands queued next */
static void *PS3_AllocStream(PS3_RenderData *data, Uint32 size, Uint32 *offset)
{
    Uint64 pos;

    size = (size + PS3_STREAM_ALIGN - 1) & ~(PS3_STREAM_ALIGN - 1);
    if (size > PS3_STREAM_SIZE) {
        return NULL;
    }

    for (;;) {
        pos = data->stream_head;
        if ((pos % PS3_STREAM_SIZE) + size > PS3_STREAM_SIZE) {
            pos += PS3_STREAM_SIZE - (pos % PS3_STREAM_SIZE); /* don't wrap inside an allocation */
        }
        if (pos + size - data->stream_tail <= PS3_STREAM_SIZE) {
            break;
        }
        PS3_ReclaimStream(data, SDL_FALSE);
        if (pos + size - data->stream_tail <= PS3_STREAM_SIZE) {
            break;
        }
        if (data->stream_num_marks == 0) {
            /* Everything in use belongs to commands queued since the last fence */
            PS3_EmitFence(data);
        }
        PS3_ReclaimStream(data, SDL_TRUE);
    }

    data->stream_head = pos + size;
    *offset = data->stream_offset + (Uint32)(pos % PS3_STREAM_SIZE);
    return data->stream + (pos % PS3_STREAM_SIZE);
}

/* Frees what the RSX is done with, without waiting */
static void PS3_ReclaimMemory(PS3_RenderData *data)
{
    PS3_ReclaimStream(data, SDL_FALSE);
    PS3_FreePendingMemory(data, SDL_FALSE);
}

/* Window and output area */

static void PS3_UpdateOutputArea(SDL_Renderer *renderer)
{
    PS3_RenderData *data = (PS3_RenderData *)renderer->driverdata;
    int w = data->screen_w, h = data->screen_h;

    if (renderer->window) {
        SDL_GetWindowSizeInPixels(renderer->window, &w, &h);
    }
    data->output.w = SDL_clamp(w, 1, data->screen_w);
    data->output.h = SDL_clamp(h, 1, data->screen_h);
    data->output.x = (data->screen_w - data->output.w) / 2;
    data->output.y = (data->screen_h - data->output.h) / 2;
    data->drawstate.viewport_dirty = SDL_TRUE;
    data->drawstate.scissor_dirty = SDL_TRUE;
}

static void PS3_CheckDisplayMode(SDL_Renderer *renderer);

static void PS3_WindowEvent(SDL_Renderer *renderer, const SDL_WindowEvent *event)
{
    if (event->event == SDL_WINDOWEVENT_SIZE_CHANGED) {
        PS3_CheckDisplayMode(renderer);
        PS3_UpdateOutputArea(renderer);
    }
}

static int PS3_GetOutputSize(SDL_Renderer *renderer, int *w, int *h)
{
    PS3_RenderData *data = (PS3_RenderData *)renderer->driverdata;

    if (w) {
        *w = data->output.w;
    }
    if (h) {
        *h = data->output.h;
    }
    return 0;
}

/* Blend modes */

static int PS3_GetBlendFactor(SDL_BlendFactor factor)
{
    switch (factor) {
    case SDL_BLENDFACTOR_ZERO:
        return CELL_GCM_ZERO;
    case SDL_BLENDFACTOR_ONE:
        return CELL_GCM_ONE;
    case SDL_BLENDFACTOR_SRC_COLOR:
        return CELL_GCM_SRC_COLOR;
    case SDL_BLENDFACTOR_ONE_MINUS_SRC_COLOR:
        return CELL_GCM_ONE_MINUS_SRC_COLOR;
    case SDL_BLENDFACTOR_SRC_ALPHA:
        return CELL_GCM_SRC_ALPHA;
    case SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA:
        return CELL_GCM_ONE_MINUS_SRC_ALPHA;
    case SDL_BLENDFACTOR_DST_COLOR:
        return CELL_GCM_DST_COLOR;
    case SDL_BLENDFACTOR_ONE_MINUS_DST_COLOR:
        return CELL_GCM_ONE_MINUS_DST_COLOR;
    case SDL_BLENDFACTOR_DST_ALPHA:
        return CELL_GCM_DST_ALPHA;
    case SDL_BLENDFACTOR_ONE_MINUS_DST_ALPHA:
        return CELL_GCM_ONE_MINUS_DST_ALPHA;
    default:
        return -1;
    }
}

static int PS3_GetBlendEquation(SDL_BlendOperation operation)
{
    switch (operation) {
    case SDL_BLENDOPERATION_ADD:
        return CELL_GCM_FUNC_ADD;
    case SDL_BLENDOPERATION_SUBTRACT:
        return CELL_GCM_FUNC_SUBTRACT;
    case SDL_BLENDOPERATION_REV_SUBTRACT:
        return CELL_GCM_FUNC_REVERSE_SUBTRACT;
    case SDL_BLENDOPERATION_MINIMUM:
        return CELL_GCM_MIN;
    case SDL_BLENDOPERATION_MAXIMUM:
        return CELL_GCM_MAX;
    default:
        return -1;
    }
}

static SDL_bool PS3_SupportsBlendMode(SDL_Renderer *renderer, SDL_BlendMode blendMode)
{
    if (PS3_GetBlendFactor(SDL_GetBlendModeSrcColorFactor(blendMode)) < 0 ||
        PS3_GetBlendFactor(SDL_GetBlendModeSrcAlphaFactor(blendMode)) < 0 ||
        PS3_GetBlendFactor(SDL_GetBlendModeDstColorFactor(blendMode)) < 0 ||
        PS3_GetBlendFactor(SDL_GetBlendModeDstAlphaFactor(blendMode)) < 0 ||
        PS3_GetBlendEquation(SDL_GetBlendModeColorOperation(blendMode)) < 0 ||
        PS3_GetBlendEquation(SDL_GetBlendModeAlphaOperation(blendMode)) < 0) {
        return SDL_FALSE;
    }
    return SDL_TRUE;
}

/* SPU copies */

/* Has the SPUs copy the request in spu_shared, waiting up to timeout ms
   (forever if 0) for them to finish: asleep on the event flag if it's a
   long copy, else looking every so often (PS3_PauseForSPU()), as the event
   flag has no timeout. */
static SDL_bool PS3_RunSPUCopy(PS3_RenderData *data, Uint32 timeout, SDL_bool long_copy)
{
    const Uint64 sent = __mftb();
    PS3_SPUShared *shared = data->spu_shared;
    const Uint64 start = timeout ? SDL_GetTicks64() : 0;
    const int count = PS3_GetSPURSTaskCount(data->spu_tasks);
    const SDL_bool sleep = (data->spu_flag && long_copy && !timeout) ? SDL_TRUE : SDL_FALSE;
    Uint32 number = ++data->spu_request;
    int i;

    if (number == 0) {
        number = data->spu_request = 1;
    }
    shared->request.number = number;
    shared->request.threads = (Uint32)count;
    shared->request.wake = sleep ? (Uint64)(uintptr_t)data->spu_flag : 0;
    __sync(); /* the request and the pixels are in memory before the SPUs read them */
    for (i = 0; i < count; ++i) {
        if (!PS3_SignalSPURSTask(data->spu_tasks, i)) {
            return SDL_FALSE;
        }
    }
    if (sleep) {
        /* Until each task that isn't done yet sets its bit. A bit left over
           from a copy that was seen to be done without waiting only means
           another look. */
        for (;;) {
            uint16_t bits = 0;

            for (i = 0; i < count; ++i) {
                if (shared->done[i].done != number) {
                    bits |= (uint16_t)(1 << i);
                }
            }
            if (!bits) {
                break;
            }
            if (cellSpursEventFlagWait(data->spu_flag, &bits, CELL_SPURS_EVENT_FLAG_AND) != CELL_OK) {
                return SDL_FALSE; /* don't know when they'll be done */
            }
        }
    }
    for (i = 0; i < count; ++i) {
        while (shared->done[i].done != number) {
            if (timeout && SDL_GetTicks64() - start > timeout) {
                return SDL_FALSE;
            }
            PS3_PauseForSPU(sent);
        }
    }
    __lwsync();
    return SDL_TRUE;
}

static void PS3_StopSPUs(PS3_RenderData *data)
{
    if (data->spu_tasks) {
        data->spu_shared->request.quit = 1;
        __sync();
        if (!PS3_DestroySPURSTasks(data->spu_tasks, PS3_SPU_START_WAIT)) {
            /* They never ran; leave everything they use rather than wait forever */
            data->spurs = NULL;
            data->spu_shared = NULL;
            data->spu_flag = NULL;
        }
        data->spu_tasks = NULL;
    }
    if (data->spu_flag) {
        cellSpursEventFlagDetachLv2EventQueue(data->spu_flag);
        free(data->spu_flag);
        data->spu_flag = NULL;
    }
    if (data->spurs) {
        PS3_ReleaseSPURS(PS3_SPURS_RENDER);
        data->spurs = NULL;
    }
    free(data->spu_shared);
    data->spu_shared = NULL;
    data->use_spus = SDL_FALSE;
}

/* Starts the SPU tasks on first use, or gives up on SPUs */
static SDL_bool PS3_StartSPUs(PS3_RenderData *data)
{
    CellSpursTaskArgument args[PS3_MAX_SPUS];
    int spus, i;

    if (data->spu_tasks) {
        return SDL_TRUE;
    }
    data->spu_shared = (PS3_SPUShared *)memalign(128, sizeof(PS3_SPUShared));
    if (!data->spu_shared) {
        goto failed;
    }
    SDL_memset(data->spu_shared, 0, sizeof(PS3_SPUShared));

    data->spurs = PS3_AcquireSPURS(PS3_SPURS_RENDER, &spus);
    if (!data->spurs) {
        goto failed;
    }
    /* Without the event flag the CPU looks every so often while it waits */
    data->spu_flag = (CellSpursEventFlag *)memalign(CELL_SPURS_EVENT_FLAG_ALIGN, sizeof(CellSpursEventFlag));
    if (data->spu_flag &&
        (cellSpursEventFlagInitializeIWL(data->spurs, data->spu_flag, CELL_SPURS_EVENT_FLAG_CLEAR_AUTO,
                                         CELL_SPURS_EVENT_FLAG_SPU2PPU) != CELL_OK ||
         cellSpursEventFlagAttachLv2EventQueue(data->spu_flag) != CELL_OK)) {
        free(data->spu_flag);
        data->spu_flag = NULL;
    }
    /* Sharing with audio, the copies give way to it now and then rather
       than keep it waiting until they're done */
    data->spu_shared->request.yield_pieces = PS3_IsSPURSShared() ? PS3_SPU_YIELD_PIECES : 0;
    spus = SDL_min(spus, PS3_MAX_SPUS);
    SDL_memset(args, 0, sizeof(args));
    for (i = 0; i < spus; ++i) {
        args[i].u32[0] = (Uint32)(uintptr_t)&data->spu_shared->request;
        args[i].u32[1] = (Uint32)(uintptr_t)&data->spu_shared->done[i];
        args[i].u32[2] = (Uint32)i;
    }
    data->spu_tasks = PS3_CreateSPURSTasks(data->spurs, "SDL render copy", PS3_SPU_TASK_PRIORITY,
                                           PS3_SPUCopy, PS3_SPU_STACK, spus, args);
    if (!data->spu_tasks) {
        goto failed;
    }

    /* Make sure they're working before giving them real copies: an empty
       copy, which they all just answer */
    data->spu_shared->request.rows = 0;
    data->spu_shared->request.row_bytes = 1;
    if (!PS3_RunSPUCopy(data, PS3_SPU_START_WAIT, SDL_FALSE)) {
        goto failed;
    }
    return SDL_TRUE;

failed:
    /* The CPU copies from now on */
    PS3_StopSPUs(data);
    return SDL_FALSE;
}

/* Copies rows of pixels into main memory, with the SPUs when they can. The
   SPUs write whole 16 byte blocks, so the destination rows must be aligned
   and have room for the last row's block. */
static void PS3_CopyRows(PS3_RenderData *data, Uint8 *dst, Uint32 dst_pitch,
                         const Uint8 *src, int src_pitch, Uint32 row_bytes, int rows)
{
    int i;

    if (data->use_spus && src_pitch > 0 && row_bytes * (Uint32)rows >= PS3_SPU_MIN_COPY &&
        ((uintptr_t)dst & 15) == 0 && (dst_pitch & 15) == 0 &&
        PS3_SPUCanAccess(src, (size_t)src_pitch * (Uint32)(rows - 1) + row_bytes) && PS3_StartSPUs(data)) {
        PS3_SPUCopyRequest *request = &data->spu_shared->request;

        request->src = (Uint64)(uintptr_t)src;
        request->dst = (Uint64)(uintptr_t)dst;
        if ((Uint32)src_pitch == dst_pitch) {
            /* One run of bytes, gaps included */
            request->src_pitch = request->dst_pitch = dst_pitch;
            request->row_bytes = dst_pitch * (Uint32)(rows - 1) + row_bytes;
            request->rows = 1;
        } else {
            request->src_pitch = (Uint32)src_pitch;
            request->dst_pitch = dst_pitch;
            request->row_bytes = row_bytes;
            request->rows = (Uint32)rows;
        }
        if (PS3_RunSPUCopy(data, 0, (row_bytes * (Uint32)rows >= PS3_SPU_SLEEP_COPY) ? SDL_TRUE : SDL_FALSE)) {
            return;
        }
    }

    for (i = 0; i < rows; ++i) {
        SDL_memcpy(dst, src, row_bytes);
        src += src_pitch;
        dst += dst_pitch;
    }
}

/* Textures */

static Uint32 PS3_GetRemap(Uint8 from_a, Uint8 from_r, Uint8 from_g, Uint8 from_b, SDL_bool opaque)
{
    return (CELL_GCM_TEXTURE_REMAP_REMAP << 14) |
           (CELL_GCM_TEXTURE_REMAP_REMAP << 12) |
           (CELL_GCM_TEXTURE_REMAP_REMAP << 10) |
           ((opaque ? CELL_GCM_TEXTURE_REMAP_ONE : CELL_GCM_TEXTURE_REMAP_REMAP) << 8) |
           ((Uint32)from_b << 6) | ((Uint32)from_g << 4) | ((Uint32)from_r << 2) | (Uint32)from_a;
}

static void PS3_SetupGcmTexture(CellGcmTexture *gcm, Uint8 gcm_format, Uint32 remap, int w, int h,
                                Uint8 location, Uint32 pitch, Uint32 offset)
{
    /* No pitch means swizzled */
    gcm->format = gcm_format | (pitch ? CELL_GCM_TEXTURE_LN : CELL_GCM_TEXTURE_SZ) | CELL_GCM_TEXTURE_NR;
    gcm->mipmap = 1;
    gcm->dimension = CELL_GCM_TEXTURE_DIMENSION_2;
    gcm->cubemap = CELL_GCM_FALSE;
    gcm->remap = remap;
    gcm->width = (Uint16)w;
    gcm->height = (Uint16)h;
    gcm->depth = 1;
    gcm->location = location;
    gcm->pitch = pitch;
    gcm->offset = offset;
}

/* The units of a plane covering 'count' pixels from 'start' */
static void PS3_GetPlaneUnits(int start, int count, int shift, int *first, int *units)
{
    *first = start >> shift;
    *units = ((start + count + (1 << shift) - 1) >> shift) - *first;
}

static int PS3_CreateYUVTexture(PS3_RenderData *data, SDL_Texture *texture, const PS3_YUVFormat *yuv)
{
    PS3_TextureData *texdata;
    Uint32 size = 0;
    int i, first, units, rows;

    texdata = (PS3_TextureData *)SDL_calloc(1, sizeof(*texdata));
    if (!texdata) {
        return SDL_OutOfMemory();
    }
    texdata->yuv = yuv;
    texdata->tile = PS3_NO_TILE;
    texdata->storage_format = texture->format;

    for (i = 0; i < yuv->num_planes; ++i) {
        const PS3_YUVPlane *plane = &yuv->planes[i];
        PS3_GetPlaneUnits(0, texture->w, plane->x_shift, &first, &units);
        PS3_GetPlaneUnits(0, texture->h, plane->y_shift, &first, &rows);
        size = (size + PS3_TEXTURE_ALIGN - 1) & ~(PS3_TEXTURE_ALIGN - 1);
        texdata->planes[i].offset = size;
        texdata->planes[i].pitch = ((Uint32)units * plane->unit_bytes + PS3_PITCH_ALIGN - 1) & ~(PS3_PITCH_ALIGN - 1);
        size += texdata->planes[i].pitch * (Uint32)rows;
    }

    texdata->location = CELL_GCM_LOCATION_LOCAL;
    texdata->pixels = rsxMemalign(PS3_TEXTURE_ALIGN, size);
    if (!texdata->pixels) {
        texdata->pixels = PS3_AllocIOMemory(data, size);
        texdata->location = CELL_GCM_LOCATION_MAIN;
        if (!texdata->pixels) {
            SDL_free(texdata);
            return SDL_SetError("Out of memory for a %dx%d texture", texture->w, texture->h);
        }
    }
    if (cellGcmAddressToOffset(texdata->pixels, &texdata->offset) != CELL_OK) {
        PS3_FreeMemoryNow(data, texdata->pixels, texdata->location == CELL_GCM_LOCATION_LOCAL, PS3_NO_TILE);
        SDL_free(texdata);
        return SDL_SetError("cellGcmAddressToOffset() failed");
    }

    for (i = 0; i < yuv->num_views; ++i) {
        const PS3_YUVView *view = &yuv->views[i];
        const PS3_PlaneData *plane = &texdata->planes[view->plane];
        int w, h;
        PS3_GetPlaneUnits(0, texture->w, view->x_shift, &first, &w);
        PS3_GetPlaneUnits(0, texture->h, yuv->planes[view->plane].y_shift, &first, &h);
        PS3_SetupGcmTexture(&texdata->views[i], view->gcm_format,
                            PS3_GetRemap(CELL_GCM_TEXTURE_REMAP_FROM_A, view->from_x, view->from_y, view->from_x, SDL_TRUE),
                            w, h, texdata->location, plane->pitch, texdata->offset + plane->offset);
    }

    texture->driverdata = texdata;
    return 0;
}

/* Static textures whose sides are powers of two are kept swizzled
   (SDL_HINT_PS3_RENDER_SWIZZLE): the RSX reads them faster when they're
   turned or scaled down. The others can't be (swizzling needs powers of
   two), and streaming textures and render targets are kept row by row for
   locking and drawing into. */
static const struct PS3_DecodedFormat *PS3_GetDecodedFormat(Uint32 format);

static SDL_bool PS3_CanSwizzle(const SDL_Texture *texture)
{
    /* Textures in formats the RSX can't read are drawn into, as swizzled
       surfaces. Drawing into one a texel wide hangs the RSX, so those are
       swizzled only from 8 by 8 (smaller ones gain nothing from it). */
    if (PS3_GetDecodedFormat(texture->format) && (texture->w < 8 || texture->h < 8)) {
        return SDL_FALSE;
    }
    return texture->access == SDL_TEXTUREACCESS_STATIC &&
           (PS3_GetTextureFormat(texture->format) || PS3_GetDecodedFormat(texture->format)) &&
           texture->w >= 1 && texture->w < 4096 && !(texture->w & (texture->w - 1)) &&
           texture->h >= 1 && texture->h < 4096 && !(texture->h & (texture->h - 1)) &&
           SDL_GetHintBoolean(SDL_HINT_PS3_RENDER_SWIZZLE, SDL_TRUE);
}

static int PS3_CreateTexture(SDL_Renderer *renderer, SDL_Texture *texture)
{
    PS3_RenderData *data = (PS3_RenderData *)renderer->driverdata;
    const PS3_TextureFormat *format = PS3_GetTextureFormat(texture->format);
    const PS3_YUVFormat *yuv = PS3_GetYUVFormat(texture->format);
    PS3_TextureData *texdata;
    Uint32 row_bytes;

    if (yuv) {
        return PS3_CreateYUVTexture(data, texture, yuv); /* SDL never makes them render targets */
    }
    if (!format && PS3_CanConvertFormat(texture->format)) {
        /* The RSX can't read it (24 bit, RGB332, ARGB2101010): updates are
           converted to 32 bit */
        format = PS3_GetTextureFormat(SDL_ISPIXELFORMAT_ALPHA(texture->format) ? SDL_PIXELFORMAT_ARGB8888 : SDL_PIXELFORMAT_RGB888);
    }
    if (!format) {
        return SDL_SetError("Unsupported texture format");
    }
    if (texture->access == SDL_TEXTUREACCESS_TARGET) {
        /* The RSX draws into ARGB8888 */
        format = PS3_GetTextureFormat(format->opaque ? SDL_PIXELFORMAT_RGB888 : SDL_PIXELFORMAT_ARGB8888);
    }

    texdata = (PS3_TextureData *)SDL_calloc(1, sizeof(*texdata));
    if (!texdata) {
        return SDL_OutOfMemory();
    }
    texdata->bytes_per_pixel = format->bytes_per_pixel;
    texdata->storage_format = format->format;
    texdata->w = texture->w;
    texdata->h = texture->h;
    row_bytes = (Uint32)texture->w * texdata->bytes_per_pixel;

    texdata->location = CELL_GCM_LOCATION_LOCAL;
    if (texture->access == SDL_TEXTUREACCESS_TARGET) {
        texdata->pixels = PS3_AllocSurfaceMemory(data, row_bytes, (Uint32)texture->h, SDL_TRUE, &texdata->pitch, &texdata->tile);
    } else if (PS3_CanSwizzle(texture)) {
        /* Swizzled, so that texels near each other on screen are near each
           other in memory however the texture is turned or scaled */
        texdata->pixels = rsxMemalign(PS3_TEXTURE_ALIGN, row_bytes * (Uint32)texture->h);
        texdata->pitch = 0;
        texdata->swizzled = texdata->pixels ? SDL_TRUE : SDL_FALSE;
        texdata->tile = PS3_NO_TILE;
    } else {
        texdata->pitch = (row_bytes + PS3_PITCH_ALIGN - 1) & ~(PS3_PITCH_ALIGN - 1);
        texdata->pixels = rsxMemalign(PS3_TEXTURE_ALIGN, texdata->pitch * (Uint32)texture->h);
        texdata->tile = PS3_NO_TILE;
    }
    if (!texdata->pixels) {
        /* The RSX can use main memory too, only more slowly */
        texdata->pitch = (row_bytes + PS3_PITCH_ALIGN - 1) & ~(PS3_PITCH_ALIGN - 1);
        texdata->pixels = PS3_AllocIOMemory(data, texdata->pitch * (Uint32)texture->h);
        texdata->location = CELL_GCM_LOCATION_MAIN;
        if (!texdata->pixels) {
            SDL_free(texdata);
            return SDL_SetError("Out of memory for a %dx%d texture", texture->w, texture->h);
        }
    }

    if (cellGcmAddressToOffset(texdata->pixels, &texdata->offset) != CELL_OK) {
        PS3_FreeMemoryNow(data, texdata->pixels, texdata->location == CELL_GCM_LOCATION_LOCAL, texdata->tile);
        SDL_free(texdata);
        return SDL_SetError("cellGcmAddressToOffset() failed");
    }

    /* Each output channel comes from the channel the format keeps it in, and
       alpha is always one in textures without alpha */
    PS3_SetupGcmTexture(&texdata->gcm, format->gcm_format,
                        PS3_GetRemap(format->from_a, format->from_r, format->from_g, format->from_b, format->opaque),
                        texture->w, texture->h, texdata->location, texdata->pitch, texdata->offset);

    texture->driverdata = texdata;
    return 0;
}

/* Queues an RSX copy from main memory into a texture */
static void PS3_QueueTextureUpload(PS3_RenderData *data, PS3_TextureData *texdata, int x, int y, int w, int h,
                                   Uint32 src_offset, Uint32 src_pitch, int src_x, int src_y)
{
    /* The RSX may still be drawing with the old pixels */
    if (data->drawn_since_barrier) {
        PS3_Barrier(data);
    }
    if (texdata->swizzled) {
        /* The RSX swizzles the rows as it copies them */
        cellGcmSetConvertSwizzleFormat(data->context, texdata->offset, (Uint32)texdata->w, (Uint32)texdata->h,
                                       (Uint32)x, (Uint32)y, src_offset, src_pitch, (Uint32)src_x, (Uint32)src_y,
                                       (Uint32)w, (Uint32)h, texdata->bytes_per_pixel, CELL_GCM_TRANSFER_MAIN_TO_LOCAL);
        data->need_barrier = SDL_TRUE;
        return;
    }
    cellGcmSetTransferImage(data->context,
                            texdata->location == CELL_GCM_LOCATION_LOCAL ? CELL_GCM_TRANSFER_MAIN_TO_LOCAL : CELL_GCM_TRANSFER_MAIN_TO_MAIN,
                            texdata->offset, texdata->pitch, x, y,
                            src_offset, src_pitch, src_x, src_y, w, h, (int)texdata->bytes_per_pixel);
    data->need_barrier = SDL_TRUE;
}

/* Updates the planes of a YUV texture covering 'rect'; src[i] points at the
   first unit of plane i to copy */
static int PS3_UpdateYUVPlanes(PS3_RenderData *data, PS3_TextureData *texdata, const SDL_Rect *rect,
                               const Uint8 *const src[], const int src_pitch[])
{
    int i;

    for (i = 0; i < texdata->yuv->num_planes; ++i) {
        const PS3_YUVPlane *plane = &texdata->yuv->planes[i];
        const PS3_PlaneData *plane_data = &texdata->planes[i];
        const Uint8 *src_row = src[i];
        int x, units, y, rows, done = 0;
        Uint32 row_bytes, stream_pitch;
        int max_rows;

        PS3_GetPlaneUnits(rect->x, rect->w, plane->x_shift, &x, &units);
        PS3_GetPlaneUnits(rect->y, rect->h, plane->y_shift, &y, &rows);
        row_bytes = (Uint32)units * plane->unit_bytes;
        stream_pitch = (row_bytes + PS3_PITCH_ALIGN - 1) & ~(PS3_PITCH_ALIGN - 1);
        max_rows = SDL_max(1, (PS3_STREAM_SIZE / 4) / (int)stream_pitch);

        /* Large updates go in bands that fit in the streaming buffer */
        while (done < rows) {
            const int band = SDL_min(rows - done, max_rows);
            Uint32 offset;
            Uint8 *dst = (Uint8 *)PS3_AllocStream(data, stream_pitch * (Uint32)band, &offset);

            if (!dst) {
                return SDL_SetError("Texture update too large");
            }
            PS3_CopyRows(data, dst, stream_pitch, src_row, src_pitch[i], row_bytes, band);
            src_row += (ptrdiff_t)src_pitch[i] * band;

            /* The RSX may still be drawing with the old pixels */
            if (data->drawn_since_barrier) {
                PS3_Barrier(data);
            }
            cellGcmSetTransferData(data->context,
                                   texdata->location == CELL_GCM_LOCATION_LOCAL ? CELL_GCM_TRANSFER_MAIN_TO_LOCAL : CELL_GCM_TRANSFER_MAIN_TO_MAIN,
                                   texdata->offset + plane_data->offset + (Uint32)(y + done) * plane_data->pitch + (Uint32)x * plane->unit_bytes,
                                   plane_data->pitch, offset, stream_pitch, row_bytes, (Uint32)band);
            data->need_barrier = SDL_TRUE;
            done += band;
        }
    }
    return 0;
}

/* Updates a YUV texture from planes laid out one after the other, the way
   SDL_UpdateTexture() takes them: the first with 'pitch' bytes per row, the
   others with half as many units per row */
static int PS3_UpdateYUVTexture(PS3_RenderData *data, PS3_TextureData *texdata, const SDL_Rect *rect,
                                const void *pixels, int pitch)
{
    const Uint8 *src[PS3_MAX_PLANES];
    int src_pitch[PS3_MAX_PLANES];
    int i, first, rows;

    src[0] = (const Uint8 *)pixels;
    src_pitch[0] = pitch;
    for (i = 1; i < texdata->yuv->num_planes; ++i) {
        const PS3_YUVPlane *prev = &texdata->yuv->planes[i - 1];
        PS3_GetPlaneUnits(0, rect->h, prev->y_shift, &first, &rows);
        src[i] = src[i - 1] + (ptrdiff_t)src_pitch[i - 1] * rows;
        src_pitch[i] = texdata->yuv->planes[i].unit_bytes * ((pitch + 1) / 2);
    }
    return PS3_UpdateYUVPlanes(data, texdata, rect, src, src_pitch);
}

static int PS3_UpdateTextureYUV(SDL_Renderer *renderer, SDL_Texture *texture, const SDL_Rect *rect,
                                const Uint8 *Yplane, int Ypitch, const Uint8 *Uplane, int Upitch,
                                const Uint8 *Vplane, int Vpitch)
{
    PS3_TextureData *texdata = (PS3_TextureData *)texture->driverdata;
    const Uint8 *src[PS3_MAX_PLANES];
    int src_pitch[PS3_MAX_PLANES];

    /* The planes in SDL's order: YV12 has V first */
    src[0] = Yplane;
    src_pitch[0] = Ypitch;
    if (texture->format == SDL_PIXELFORMAT_YV12) {
        src[1] = Vplane;
        src_pitch[1] = Vpitch;
        src[2] = Uplane;
        src_pitch[2] = Upitch;
    } else {
        src[1] = Uplane;
        src_pitch[1] = Upitch;
        src[2] = Vplane;
        src_pitch[2] = Vpitch;
    }
    return PS3_UpdateYUVPlanes((PS3_RenderData *)renderer->driverdata, texdata, rect, src, src_pitch);
}

static int PS3_UpdateTextureNV(SDL_Renderer *renderer, SDL_Texture *texture, const SDL_Rect *rect,
                               const Uint8 *Yplane, int Ypitch, const Uint8 *UVplane, int UVpitch)
{
    PS3_TextureData *texdata = (PS3_TextureData *)texture->driverdata;
    const Uint8 *src[PS3_MAX_PLANES];
    int src_pitch[PS3_MAX_PLANES];

    src[0] = Yplane;
    src_pitch[0] = Ypitch;
    src[1] = UVplane;
    src_pitch[1] = UVpitch;
    return PS3_UpdateYUVPlanes((PS3_RenderData *)renderer->driverdata, texdata, rect, src, src_pitch);
}

static SDL_bool PS3_DrawIntoTexture(PS3_RenderData *data, SDL_Texture *target, PS3_Shader shader, const CellGcmTexture *gcm,
                                    int x, int y, int w, int h, float u, float v);

/* Updates of render targets in another format the RSX reads: it converts
   them while drawing them in, much faster than the CPU could */
static int PS3_UpdateTargetWithRSX(PS3_RenderData *data, SDL_Texture *texture,
                                   const SDL_Rect *rect, const void *pixels, int pitch)
{
    const PS3_TextureFormat *format = PS3_GetTextureFormat(texture->format);
    const Uint8 *src = (const Uint8 *)pixels;
    const Uint32 length = (Uint32)rect->w * format->bytes_per_pixel;
    CellGcmTexture gcm;
    const Uint32 stream_pitch = (length + PS3_PITCH_ALIGN - 1) & ~(PS3_PITCH_ALIGN - 1);
    const int max_rows = SDL_max(1, (PS3_STREAM_SIZE / 4) / (int)stream_pitch);
    int y = 0;

    while (y < rect->h) {
        const int rows = SDL_min(rect->h - y, max_rows);
        Uint32 offset;
        Uint8 *dst = (Uint8 *)PS3_AllocStream(data, stream_pitch * (Uint32)rows, &offset);

        if (!dst) {
            return SDL_SetError("Texture update too large");
        }
        PS3_CopyRows(data, dst, stream_pitch, src, pitch, length, rows);
        PS3_SetupGcmTexture(&gcm, format->gcm_format,
                            PS3_GetRemap(format->from_a, format->from_r, format->from_g, format->from_b, format->opaque),
                            rect->w, rows, CELL_GCM_LOCATION_MAIN, stream_pitch, offset);
        if (!PS3_DrawIntoTexture(data, texture, PS3_SHADER_TEXTURE, &gcm, rect->x, rect->y + y, rect->w, rows, 1.0f, 1.0f)) {
            return SDL_SetError("Texture update too large");
        }
        src += (ptrdiff_t)pitch * rows;
        y += rows;
    }
    return 0;
}

/* Formats the RSX has no texture format for: their bytes are read as 8 or
   32 bit texels and decoded by a fragment program, drawing them into the
   texture, which is kept in ARGB8888 (or RGB888) */
typedef struct PS3_DecodedFormat
{
    Uint32 format;
    PS3_Shader shader;
    Uint8 gcm_format;
    Uint8 texels;   /* per pixel */
    Uint32 remap;
} PS3_DecodedFormat;

#define PS3_REMAP_BYTE ((CELL_GCM_TEXTURE_REMAP_REMAP << 14) | (CELL_GCM_TEXTURE_REMAP_REMAP << 12) | \
                        (CELL_GCM_TEXTURE_REMAP_REMAP << 10) | (CELL_GCM_TEXTURE_REMAP_REMAP << 8) |   \
                        (CELL_GCM_TEXTURE_REMAP_FROM_B << 6) | (CELL_GCM_TEXTURE_REMAP_FROM_B << 4) |   \
                        (CELL_GCM_TEXTURE_REMAP_FROM_B << 2) | CELL_GCM_TEXTURE_REMAP_FROM_B)

static const PS3_DecodedFormat *PS3_GetDecodedFormat(Uint32 format)
{
    static PS3_DecodedFormat formats[] = {
        { SDL_PIXELFORMAT_RGB24, PS3_SHADER_RGB24, CELL_GCM_TEXTURE_B8, 3, PS3_REMAP_BYTE },
        { SDL_PIXELFORMAT_BGR24, PS3_SHADER_BGR24, CELL_GCM_TEXTURE_B8, 3, PS3_REMAP_BYTE },
        { SDL_PIXELFORMAT_RGB332, PS3_SHADER_RGB332, CELL_GCM_TEXTURE_B8, 1, PS3_REMAP_BYTE },
        { SDL_PIXELFORMAT_ARGB2101010, PS3_SHADER_ARGB2101010, CELL_GCM_TEXTURE_A8R8G8B8, 1, 0 }
    };
    int i;

    formats[3].remap = PS3_GetRemap(PS3_ARGB, SDL_FALSE);
    for (i = 0; i < (int)SDL_arraysize(formats); ++i) {
        if (formats[i].format == format) {
            return &formats[i];
        }
    }
    return NULL;
}

/* The RSX reads textures at most 4096 texels wide, so wider rows are drawn
   in strips; 1280 pixels of 3 bytes keep each strip 128 byte aligned */
#define PS3_DECODE_STRIP 1280

static int PS3_UpdateDecoded(PS3_RenderData *data, SDL_Texture *texture, const PS3_DecodedFormat *decoded,
                             const SDL_Rect *rect, const void *pixels, int pitch)
{
    const int bpp = SDL_BYTESPERPIXEL(texture->format);
    const Uint8 *src = (const Uint8 *)pixels;
    const Uint32 length = (Uint32)rect->w * (Uint32)bpp;
    const Uint32 stream_pitch = (length + PS3_PITCH_ALIGN - 1) & ~(PS3_PITCH_ALIGN - 1);
    const int max_rows = SDL_max(1, (PS3_STREAM_SIZE / 4) / (int)stream_pitch);
    int y = 0;

    while (y < rect->h) {
        const int rows = SDL_min(rect->h - y, max_rows);
        Uint32 offset;
        Uint8 *dst = (Uint8 *)PS3_AllocStream(data, stream_pitch * (Uint32)rows, &offset);
        int x;

        if (!dst) {
            return SDL_SetError("Texture update too large");
        }
        PS3_CopyRows(data, dst, stream_pitch, src, pitch, length, rows);
        for (x = 0; x < rect->w; x += PS3_DECODE_STRIP) {
            const int w = SDL_min(rect->w - x, PS3_DECODE_STRIP);
            CellGcmTexture gcm;

            /* Texture coordinates in texels, so the program finds the pixel's bytes */
            PS3_SetupGcmTexture(&gcm, decoded->gcm_format, decoded->remap, w * decoded->texels, rows,
                                CELL_GCM_LOCATION_MAIN, stream_pitch, offset + (Uint32)(x * bpp));
            gcm.format |= CELL_GCM_TEXTURE_UN;
            if (!PS3_DrawIntoTexture(data, texture, decoded->shader, &gcm, rect->x + x, rect->y + y, w, rows,
                                     (float)w, (float)rows)) {
                return SDL_SetError("Texture update too large");
            }
        }
        src += (ptrdiff_t)pitch * rows;
        y += rows;
    }
    return 0;
}

static int PS3_UpdateTexture(SDL_Renderer *renderer, SDL_Texture *texture,
                             const SDL_Rect *rect, const void *pixels, int pitch)
{
    PS3_RenderData *data = (PS3_RenderData *)renderer->driverdata;
    PS3_TextureData *texdata = (PS3_TextureData *)texture->driverdata;
    const Uint8 *src = (const Uint8 *)pixels;
    const SDL_bool convert = (texdata->storage_format != texture->format) ? SDL_TRUE : SDL_FALSE;
    const Uint32 length = (Uint32)rect->w * texdata->bytes_per_pixel;
    const Uint32 stream_pitch = (length + PS3_PITCH_ALIGN - 1) & ~(PS3_PITCH_ALIGN - 1);
    const int max_rows = SDL_max(1, (PS3_STREAM_SIZE / 4) / (int)stream_pitch);
    int y = 0;

    if (texdata->yuv) {
        return PS3_UpdateYUVTexture(data, texdata, rect, pixels, pitch);
    }
    if (convert && texture->access == SDL_TEXTUREACCESS_TARGET && PS3_GetTextureFormat(texture->format)) {
        return PS3_UpdateTargetWithRSX(data, texture, rect, pixels, pitch);
    }
    if (convert && PS3_GetDecodedFormat(texture->format)) {
        return PS3_UpdateDecoded(data, texture, PS3_GetDecodedFormat(texture->format), rect, pixels, pitch);
    }

    /* Large updates go in bands that fit in the streaming buffer */
    while (y < rect->h) {
        const int rows = SDL_min(rect->h - y, max_rows);
        Uint32 offset;
        Uint8 *dst = (Uint8 *)PS3_AllocStream(data, stream_pitch * (Uint32)rows, &offset);

        if (!dst) {
            return SDL_SetError("Texture update too large");
        }
        if (convert) {
            /* Formats the RSX can't read, and render targets in other formats than it draws in */
            if (PS3_ConvertPixels(rect->w, rows, texture->format, src, pitch,
                                  texdata->storage_format, dst, (int)stream_pitch, SDL_FALSE) < 0) {
                return -1;
            }
        } else {
            PS3_CopyRows(data, dst, stream_pitch, src, pitch, length, rows);
        }
        src += (ptrdiff_t)pitch * rows;
        PS3_QueueTextureUpload(data, texdata, rect->x, rect->y + y, rect->w, rows, offset, stream_pitch, 0, 0);
        y += rows;
    }
    return 0;
}

static int PS3_LockTexture(SDL_Renderer *renderer, SDL_Texture *texture,
                           const SDL_Rect *rect, void **pixels, int *pitch)
{
    PS3_RenderData *data = (PS3_RenderData *)renderer->driverdata;
    PS3_TextureData *texdata = (PS3_TextureData *)texture->driverdata;

    if (texdata->storage_format != texture->format) {
        /* Converted on unlock, like an update */
        const int convert_pitch = texture->w * SDL_BYTESPERPIXEL(texture->format);
        if (!texdata->staging) {
            texdata->staging = SDL_malloc((size_t)convert_pitch * texture->h);
            if (!texdata->staging) {
                return SDL_OutOfMemory();
            }
        }
        texdata->locked_rect = *rect;
        *pixels = (Uint8 *)texdata->staging + rect->y * convert_pitch + rect->x * SDL_BYTESPERPIXEL(texture->format);
        *pitch = convert_pitch;
        return 0;
    }
    if (texdata->yuv) {
        /* SDL's layout, with no padding, copied on unlock like an update */
        const int yuv_pitch = texture->w * SDL_BYTESPERPIXEL(texture->format);
        if (!texdata->staging) {
            const size_t size = (size_t)yuv_pitch * texture->h + 2 * (size_t)((yuv_pitch + 1) / 2) * ((texture->h + 1) / 2);
            texdata->staging = SDL_calloc(1, size);
            if (!texdata->staging) {
                return SDL_OutOfMemory();
            }
        }
        texdata->locked_rect = *rect;
        *pixels = (Uint8 *)texdata->staging + rect->y * yuv_pitch + rect->x * SDL_BYTESPERPIXEL(texture->format);
        *pitch = yuv_pitch;
        return 0;
    }

    if (!texdata->staging) {
        texdata->staging = PS3_AllocIOMemory(data, texdata->pitch * (Uint32)texture->h);
        if (!texdata->staging) {
            return SDL_OutOfMemory();
        }
        if (cellGcmAddressToOffset(texdata->staging, &texdata->staging_offset) != CELL_OK) {
            PS3_FreeIOMemory(data, texdata->staging);
            texdata->staging = NULL;
            return SDL_SetError("cellGcmAddressToOffset() failed");
        }
    } else if (texdata->staging_fence) {
        /* The RSX may still be copying the last update */
        PS3_WaitFence(data, texdata->staging_fence);
    }

    texdata->locked_rect = *rect;
    *pixels = (Uint8 *)texdata->staging + rect->y * texdata->pitch + rect->x * texdata->bytes_per_pixel;
    *pitch = (int)texdata->pitch;
    return 0;
}

static void PS3_UnlockTexture(SDL_Renderer *renderer, SDL_Texture *texture)
{
    PS3_RenderData *data = (PS3_RenderData *)renderer->driverdata;
    PS3_TextureData *texdata = (PS3_TextureData *)texture->driverdata;
    const SDL_Rect *rect = &texdata->locked_rect;

    if (rect->w <= 0 || rect->h <= 0) {
        return;
    }
    if (texdata->storage_format != texture->format) {
        const int convert_pitch = texture->w * SDL_BYTESPERPIXEL(texture->format);
        PS3_UpdateTexture(renderer, texture, rect,
                          (const Uint8 *)texdata->staging + rect->y * convert_pitch + rect->x * SDL_BYTESPERPIXEL(texture->format),
                          convert_pitch);
        return;
    }
    if (texdata->yuv) {
        /* The planes come one after the other, so the whole texture is updated */
        SDL_Rect all;
        all.x = 0;
        all.y = 0;
        all.w = texture->w;
        all.h = texture->h;
        PS3_UpdateYUVTexture(data, texdata, &all, texdata->staging, texture->w * SDL_BYTESPERPIXEL(texture->format));
        return;
    }
    PS3_QueueTextureUpload(data, texdata, rect->x, rect->y, rect->w, rect->h,
                           texdata->staging_offset, texdata->pitch, rect->x, rect->y);
    texdata->staging_fence = PS3_NextFence(data);
}

static void PS3_SetTextureScaleMode(SDL_Renderer *renderer, SDL_Texture *texture, SDL_ScaleMode scaleMode)
{
    /* texture->scaleMode is used when the texture is bound */
}

static int PS3_SetRenderTarget(SDL_Renderer *renderer, SDL_Texture *texture)
{
    PS3_RenderData *data = (PS3_RenderData *)renderer->driverdata;

    if (data->drawstate.target) {
        /* What was drawn into the old target may be read by the next draws */
        data->need_barrier = SDL_TRUE;
    }
    data->drawstate.target = texture;
    data->drawstate.surface_dirty = SDL_TRUE;
    return 0;
}

static void PS3_DestroyTexture(SDL_Renderer *renderer, SDL_Texture *texture)
{
    PS3_RenderData *data = (PS3_RenderData *)renderer->driverdata;
    PS3_TextureData *texdata = (PS3_TextureData *)texture->driverdata;

    if (!texdata) {
        return;
    }
    if (data->drawstate.texture == texture) {
        data->drawstate.texture = NULL;
    }
    if (data->drawstate.target == texture) {
        data->drawstate.target = NULL;
        data->drawstate.surface_dirty = SDL_TRUE;
    }

    /* The RSX may still be using the memory */
    if (texdata->tile != PS3_NO_TILE) {
        /* Tile regions may only change while the RSX is idle */
        PS3_WaitIdle(data);
        PS3_FreeMemoryNow(data, texdata->pixels, SDL_TRUE, texdata->tile);
    } else {
        PS3_FreeMemoryLater(data, texdata->pixels, texdata->location == CELL_GCM_LOCATION_LOCAL);
    }
    if (texdata->staging) {
        if (texdata->yuv || texdata->storage_format != texture->format) {
            SDL_free(texdata->staging);
        } else {
            PS3_FreeMemoryLater(data, texdata->staging, SDL_FALSE);
        }
    }
    SDL_free(texdata);
    texture->driverdata = NULL;
}

/* Queueing */

static int PS3_QueueNoOp(SDL_Renderer *renderer, SDL_RenderCommand *cmd)
{
    return 0; /* viewport and draw color are read from the commands */
}

static int PS3_QueueDrawPoints(SDL_Renderer *renderer, SDL_RenderCommand *cmd, const SDL_FPoint *points, int count)
{
    PS3_Vertex *verts = (PS3_Vertex *)SDL_AllocateRenderVertices(renderer, count * sizeof(PS3_Vertex), 0, &cmd->data.draw.first);
    SDL_Color color;
    int i;

    if (!verts) {
        return -1;
    }
    color.r = cmd->data.draw.r;
    color.g = cmd->data.draw.g;
    color.b = cmd->data.draw.b;
    color.a = cmd->data.draw.a;

    cmd->data.draw.count = count;
    for (i = 0; i < count; ++i, ++verts) {
        /* 0.5 to hit the center of the pixel */
        verts->x = points[i].x + 0.5f;
        verts->y = points[i].y + 0.5f;
        verts->color = color;
        verts->u = verts->v = 0.0f;
    }
    return 0;
}

static int PS3_QueueDrawLines(SDL_Renderer *renderer, SDL_RenderCommand *cmd, const SDL_FPoint *points, int count)
{
    PS3_Vertex *verts = (PS3_Vertex *)SDL_AllocateRenderVertices(renderer, count * sizeof(PS3_Vertex), 0, &cmd->data.draw.first);
    SDL_Color color;
    float prevx, prevy;
    int i;

    if (!verts) {
        return -1;
    }
    color.r = cmd->data.draw.r;
    color.g = cmd->data.draw.g;
    color.b = cmd->data.draw.b;
    color.a = cmd->data.draw.a;

    cmd->data.draw.count = count;

    /* 0.5 to hit the center of the pixel */
    prevx = points[0].x + 0.5f;
    prevy = points[0].y + 0.5f;
    verts->x = prevx;
    verts->y = prevy;
    verts->color = color;
    verts->u = verts->v = 0.0f;
    ++verts;

    /* Bump the end of each segment out a quarter of a pixel to provoke the
       diamond-exit rule, so the last pixel of each segment is drawn */
    for (i = 1; i < count; ++i, ++verts) {
        const float xend = points[i].x + 0.5f;
        const float yend = points[i].y + 0.5f;
        const float angle = SDL_atan2f(yend - prevy, xend - prevx);
        prevx = xend + SDL_cosf(angle) * 0.25f;
        prevy = yend + SDL_sinf(angle) * 0.25f;
        verts->x = prevx;
        verts->y = prevy;
        verts->color = color;
        verts->u = verts->v = 0.0f;
    }
    return 0;
}

static int PS3_QueueGeometry(SDL_Renderer *renderer, SDL_RenderCommand *cmd, SDL_Texture *texture,
                             const float *xy, int xy_stride, const SDL_Color *color, int color_stride, const float *uv, int uv_stride,
                             int num_vertices, const void *indices, int num_indices, int size_indices,
                             float scale_x, float scale_y)
{
    const int count = indices ? num_indices : num_vertices;
    PS3_Vertex *verts = (PS3_Vertex *)SDL_AllocateRenderVertices(renderer, count * sizeof(PS3_Vertex), 0, &cmd->data.draw.first);
    int i;

    if (!verts) {
        return -1;
    }

    cmd->data.draw.count = count;
    size_indices = indices ? size_indices : 0;

    for (i = 0; i < count; ++i, ++verts) {
        const float *xy_;
        int j;

        if (size_indices == 4) {
            j = ((const Uint32 *)indices)[i];
        } else if (size_indices == 2) {
            j = ((const Uint16 *)indices)[i];
        } else if (size_indices == 1) {
            j = ((const Uint8 *)indices)[i];
        } else {
            j = i;
        }

        xy_ = (const float *)((const char *)xy + j * xy_stride);
        verts->x = xy_[0] * scale_x;
        verts->y = xy_[1] * scale_y;
        verts->color = *(const SDL_Color *)((const char *)color + j * color_stride);
        if (texture) {
            const float *uv_ = (const float *)((const char *)uv + j * uv_stride);
            verts->u = uv_[0];
            verts->v = uv_[1];
        } else {
            verts->u = verts->v = 0.0f;
        }
    }
    return 0;
}

/* Rectangles and copies are quads of four vertices, in this order */
static void PS3_SetQuad(PS3_Vertex *verts, const float *xy, const float *uv, SDL_Color color)
{
    int i;

    for (i = 0; i < 4; ++i, ++verts) {
        verts->x = xy[i * 2];
        verts->y = xy[i * 2 + 1];
        verts->color = color;
        verts->u = uv[i * 2];
        verts->v = uv[i * 2 + 1];
    }
}

static SDL_Color PS3_GetDrawColor(const SDL_RenderCommand *cmd)
{
    SDL_Color color;

    color.r = cmd->data.draw.r;
    color.g = cmd->data.draw.g;
    color.b = cmd->data.draw.b;
    color.a = cmd->data.draw.a;
    return color;
}

static int PS3_QueueFillRects(SDL_Renderer *renderer, SDL_RenderCommand *cmd, const SDL_FRect *rects, int count)
{
    PS3_Vertex *verts = (PS3_Vertex *)SDL_AllocateRenderVertices(renderer, count * 4 * sizeof(PS3_Vertex), 0, &cmd->data.draw.first);
    const SDL_Color color = PS3_GetDrawColor(cmd);
    static const float uv[8] = { 0.0f };
    int i;

    if (!verts) {
        return -1;
    }
    cmd->data.draw.count = count * 4;
    for (i = 0; i < count; ++i, verts += 4) {
        const SDL_FRect *r = &rects[i];
        float xy[8];

        xy[0] = r->x;
        xy[1] = r->y;
        xy[2] = r->x + r->w;
        xy[3] = r->y;
        xy[4] = r->x + r->w;
        xy[5] = r->y + r->h;
        xy[6] = r->x;
        xy[7] = r->y + r->h;
        PS3_SetQuad(verts, xy, uv, color);
    }
    return 0;
}

static void PS3_GetTextureCoords(const SDL_Texture *texture, const SDL_Rect *srcrect, float *uv)
{
    const float minu = (float)srcrect->x / (float)texture->w;
    const float minv = (float)srcrect->y / (float)texture->h;
    const float maxu = (float)(srcrect->x + srcrect->w) / (float)texture->w;
    const float maxv = (float)(srcrect->y + srcrect->h) / (float)texture->h;

    uv[0] = minu;
    uv[1] = minv;
    uv[2] = maxu;
    uv[3] = minv;
    uv[4] = maxu;
    uv[5] = maxv;
    uv[6] = minu;
    uv[7] = maxv;
}

static int PS3_QueueCopy(SDL_Renderer *renderer, SDL_RenderCommand *cmd, SDL_Texture *texture,
                         const SDL_Rect *srcrect, const SDL_FRect *dstrect)
{
    PS3_Vertex *verts = (PS3_Vertex *)SDL_AllocateRenderVertices(renderer, 4 * sizeof(PS3_Vertex), 0, &cmd->data.draw.first);
    float xy[8], uv[8];

    if (!verts) {
        return -1;
    }
    cmd->data.draw.count = 4;
    xy[0] = dstrect->x;
    xy[1] = dstrect->y;
    xy[2] = dstrect->x + dstrect->w;
    xy[3] = dstrect->y;
    xy[4] = dstrect->x + dstrect->w;
    xy[5] = dstrect->y + dstrect->h;
    xy[6] = dstrect->x;
    xy[7] = dstrect->y + dstrect->h;
    PS3_GetTextureCoords(texture, srcrect, uv);
    PS3_SetQuad(verts, xy, uv, PS3_GetDrawColor(cmd));
    return 0;
}

static int PS3_QueueCopyEx(SDL_Renderer *renderer, SDL_RenderCommand *cmd, SDL_Texture *texture,
                           const SDL_Rect *srcrect, const SDL_FRect *dstrect,
                           const double angle, const SDL_FPoint *center, const SDL_RendererFlip flip,
                           float scale_x, float scale_y)
{
    PS3_Vertex *verts = (PS3_Vertex *)SDL_AllocateRenderVertices(renderer, 4 * sizeof(PS3_Vertex), 0, &cmd->data.draw.first);
    const float radians = (float)((M_PI * angle) / 180.0);
    const float s = SDL_sinf(radians);
    const float c = SDL_cosf(radians);
    const float centerx = center->x + dstrect->x;
    const float centery = center->y + dstrect->y;
    float minx, miny, maxx, maxy;
    float xy[8], uv[8];
    int i;

    if (!verts) {
        return -1;
    }
    cmd->data.draw.count = 4;

    /* Flipping swaps the corners the texture's corners go to */
    if (flip & SDL_FLIP_HORIZONTAL) {
        minx = dstrect->x + dstrect->w;
        maxx = dstrect->x;
    } else {
        minx = dstrect->x;
        maxx = dstrect->x + dstrect->w;
    }
    if (flip & SDL_FLIP_VERTICAL) {
        miny = dstrect->y + dstrect->h;
        maxy = dstrect->y;
    } else {
        miny = dstrect->y;
        maxy = dstrect->y + dstrect->h;
    }
    xy[0] = minx;
    xy[1] = miny;
    xy[2] = maxx;
    xy[3] = miny;
    xy[4] = maxx;
    xy[5] = maxy;
    xy[6] = minx;
    xy[7] = maxy;

    /* Rotate around the center, then scale */
    for (i = 0; i < 4; ++i) {
        const float x = xy[i * 2] - centerx;
        const float y = xy[i * 2 + 1] - centery;
        xy[i * 2] = (c * x - s * y + centerx) * scale_x;
        xy[i * 2 + 1] = (s * x + c * y + centery) * scale_y;
    }
    PS3_GetTextureCoords(texture, srcrect, uv);
    PS3_SetQuad(verts, xy, uv, PS3_GetDrawColor(cmd));
    return 0;
}

/* Drawing */

static void PS3_GetSurfaceSize(PS3_RenderData *data, int *w, int *h)
{
    if (data->drawstate.target) {
        *w = data->drawstate.target->w;
        *h = data->drawstate.target->h;
    } else {
        *w = data->screen_w;
        *h = data->screen_h;
    }
}

/* Where the RSX draws: A8R8G8B8, 'pitch' bytes from row to row, or swizzled */
typedef struct
{
    Uint8 location;
    Uint32 offset;
    Uint32 pitch;
    int w, h;
    SDL_bool swizzled;
} PS3_Surface;

static void PS3_GetTextureSurface(const SDL_Texture *texture, PS3_Surface *surface)
{
    const PS3_TextureData *texdata = (const PS3_TextureData *)texture->driverdata;

    surface->location = texdata->location;
    surface->offset = texdata->offset;
    surface->pitch = texdata->pitch;
    surface->w = texture->w;
    surface->h = texture->h;
    surface->swizzled = texdata->swizzled;
}

static void PS3_SetSurfaceTo(PS3_RenderData *data, const PS3_Surface *surface)
{
    CellGcmSurface sf;
    float scale[4], offset[4];
    const int w = surface->w, h = surface->h;
    int i;

    SDL_zero(sf);
    sf.colorFormat = CELL_GCM_SURFACE_A8R8G8B8;
    sf.colorTarget = CELL_GCM_SURFACE_TARGET_0;
    sf.colorLocation[0] = surface->location;
    sf.colorOffset[0] = surface->offset;
    /* Swizzled textures (of formats the RSX can't read) are drawn into when
       updated; swizzled surfaces take no pitch */
    sf.colorPitch[0] = surface->swizzled ? 64 : surface->pitch;
    for (i = 1; i < 4; ++i) {
        sf.colorLocation[i] = CELL_GCM_LOCATION_LOCAL;
        sf.colorOffset[i] = 0;
        sf.colorPitch[i] = 64;
    }
    /* There's no depth buffer, and depth testing and writing stay disabled.
       The depth surface still needs a place, and memory with a matching tile
       layout; the color surface is both. */
    sf.depthFormat = CELL_GCM_SURFACE_Z24S8;
    sf.depthLocation = sf.colorLocation[0];
    sf.depthOffset = sf.colorOffset[0];
    sf.depthPitch = sf.colorPitch[0];
    sf.type = surface->swizzled ? CELL_GCM_SURFACE_SWIZZLE : CELL_GCM_SURFACE_PITCH;
    sf.antialias = CELL_GCM_SURFACE_CENTER_1;
    /* Drawing into a surface a pixel wide hangs the RSX. Rows are at least
       64 bytes apart, so the RSX is told they're 16 pixels wide; the scissor
       keeps it to the surface. (Swizzled surfaces can't be widened, so
       they're made only from 8 by 8.) */
    sf.width = (Uint16)((sf.type == CELL_GCM_SURFACE_PITCH) ? SDL_max(w, 16) : w);
    sf.height = (Uint16)h;
    sf.x = 0;
    sf.y = 0;
    cellGcmSetSurfaceWindow(data->context, &sf, CELL_GCM_WINDOW_ORIGIN_TOP, CELL_GCM_WINDOW_PIXEL_CENTER_HALF);

    /* Clip space covers the surface, -1 at the top left; the vertex program
       maps pixels to it */
    scale[0] = w * 0.5f;
    scale[1] = h * 0.5f;
    scale[2] = 0.5f;
    scale[3] = 0.0f;
    offset[0] = w * 0.5f;
    offset[1] = h * 0.5f;
    offset[2] = 0.5f;
    offset[3] = 0.0f;
    cellGcmSetViewport(data->context, 0, 0, (Uint16)w, (Uint16)h, 0.0f, 1.0f, scale, offset);

    data->drawstate.surface_dirty = SDL_FALSE;
    data->drawstate.viewport_dirty = SDL_TRUE;
    data->drawstate.scissor_dirty = SDL_TRUE;
}

static void PS3_SetSurface(PS3_RenderData *data)
{
    PS3_Surface surface;

    if (data->drawstate.target) {
        PS3_GetTextureSurface(data->drawstate.target, &surface);
    } else {
        surface.location = CELL_GCM_LOCATION_LOCAL;
        surface.offset = data->screen_offsets[data->current_screen];
        surface.pitch = data->screen_pitch;
        surface.w = data->screen_w;
        surface.h = data->screen_h;
        surface.swizzled = SDL_FALSE;
    }
    PS3_SetSurfaceTo(data, &surface);
}

/* The viewport in surface coordinates */
static void PS3_GetViewport(PS3_RenderData *data, SDL_Rect *viewport)
{
    *viewport = data->drawstate.viewport;
    if (!data->drawstate.target) {
        viewport->x += data->output.x;
        viewport->y += data->output.y;
    }
}

static void PS3_SetViewportTransform(PS3_RenderData *data)
{
    SDL_Rect viewport;
    float transform[4];
    int w, h;

    PS3_GetSurfaceSize(data, &w, &h);
    PS3_GetViewport(data, &viewport);
    transform[0] = 2.0f / w;
    transform[1] = 2.0f / h;
    transform[2] = (2.0f * viewport.x) / w - 1.0f;
    transform[3] = (2.0f * viewport.y) / h - 1.0f;
    cellGcmSetVertexProgramParameter(data->context, data->transform_param, transform);
    data->drawstate.viewport_dirty = SDL_FALSE;
}

static void PS3_SetScissorRect(PS3_RenderData *data, const SDL_Rect *rect)
{
    if (rect->w <= 0 || rect->h <= 0) {
        data->drawstate.scissor_empty = SDL_TRUE;
    } else {
        data->drawstate.scissor_empty = SDL_FALSE;
        cellGcmSetScissor(data->context, (Uint16)rect->x, (Uint16)rect->y, (Uint16)rect->w, (Uint16)rect->h);
    }
}

static void PS3_SetScissor(PS3_RenderData *data)
{
    SDL_Rect surface_rect, clip;

    surface_rect.x = surface_rect.y = 0;
    PS3_GetSurfaceSize(data, &surface_rect.w, &surface_rect.h);
    if (!data->drawstate.target) {
        surface_rect = data->output;
    }

    PS3_GetViewport(data, &clip);
    if (data->drawstate.cliprect_enabled) {
        SDL_Rect r = data->drawstate.cliprect;
        r.x += clip.x;
        r.y += clip.y;
        if (!SDL_IntersectRect(&clip, &r, &clip)) {
            clip.w = clip.h = 0;
        }
    }
    if (!SDL_IntersectRect(&clip, &surface_rect, &clip)) {
        clip.w = clip.h = 0;
    }
    PS3_SetScissorRect(data, &clip);
    data->drawstate.scissor_dirty = SDL_FALSE;
}

static void PS3_SetBlendMode(PS3_RenderData *data, SDL_BlendMode blend)
{
    if (data->drawstate.blend_valid && data->drawstate.blend == blend) {
        return;
    }
    if (blend == SDL_BLENDMODE_NONE) {
        cellGcmSetBlendEnable(data->context, CELL_GCM_FALSE);
    } else {
        cellGcmSetBlendEnable(data->context, CELL_GCM_TRUE);
        cellGcmSetBlendFunc(data->context,
                            (Uint16)PS3_GetBlendFactor(SDL_GetBlendModeSrcColorFactor(blend)),
                            (Uint16)PS3_GetBlendFactor(SDL_GetBlendModeDstColorFactor(blend)),
                            (Uint16)PS3_GetBlendFactor(SDL_GetBlendModeSrcAlphaFactor(blend)),
                            (Uint16)PS3_GetBlendFactor(SDL_GetBlendModeDstAlphaFactor(blend)));
        cellGcmSetBlendEquation(data->context,
                                (Uint16)PS3_GetBlendEquation(SDL_GetBlendModeColorOperation(blend)),
                                (Uint16)PS3_GetBlendEquation(SDL_GetBlendModeAlphaOperation(blend)));
    }
    data->drawstate.blend = blend;
    data->drawstate.blend_valid = SDL_TRUE;
}

static void PS3_SetTextureUnit(PS3_RenderData *data, Uint8 unit, const CellGcmTexture *gcm, Uint8 filter)
{
    cellGcmSetTexture(data->context, unit, gcm);
    cellGcmSetTextureControl(data->context, unit, CELL_GCM_TRUE, 0, 12 << 8, CELL_GCM_TEXTURE_MAX_ANISO_1);
    cellGcmSetTextureAddress(data->context, unit, CELL_GCM_TEXTURE_CLAMP_TO_EDGE, CELL_GCM_TEXTURE_CLAMP_TO_EDGE,
                             CELL_GCM_TEXTURE_CLAMP_TO_EDGE, CELL_GCM_TEXTURE_UNSIGNED_REMAP_NORMAL,
                             CELL_GCM_TEXTURE_ZFUNC_NEVER, 0);
    cellGcmSetTextureFilter(data->context, unit, 0, filter, filter, CELL_GCM_TEXTURE_CONVOLUTION_QUINCUNX);
}

static void PS3_BindTexture(PS3_RenderData *data, SDL_Texture *texture)
{
    const PS3_TextureData *texdata = (const PS3_TextureData *)texture->driverdata;
    Uint8 filter;
    int i;

    if (data->drawstate.texture == texture && data->drawstate.scale_mode == texture->scaleMode) {
        return;
    }
    filter = (texture->scaleMode == SDL_ScaleModeNearest) ? CELL_GCM_TEXTURE_NEAREST : CELL_GCM_TEXTURE_LINEAR;
    if (texdata->yuv) {
        for (i = 0; i < texdata->yuv->num_views; ++i) {
            PS3_SetTextureUnit(data, (Uint8)i, &texdata->views[i], filter);
        }
    } else {
        PS3_SetTextureUnit(data, 0, &texdata->gcm, filter);
    }
    data->drawstate.texture = texture;
    data->drawstate.scale_mode = texture->scaleMode;
}

static void PS3_SetVertexArrays(PS3_RenderData *data)
{
    const Uint32 offset = data->vertices_offset;

    cellGcmSetVertexDataArray(data->context, data->position_index, 0, sizeof(PS3_Vertex), 2,
                              CELL_GCM_VERTEX_F, CELL_GCM_LOCATION_MAIN, offset + offsetof(PS3_Vertex, x));
    cellGcmSetVertexDataArray(data->context, data->color_index, 0, sizeof(PS3_Vertex), 4,
                              CELL_GCM_VERTEX_UB, CELL_GCM_LOCATION_MAIN, offset + offsetof(PS3_Vertex, color));
    cellGcmSetVertexDataArray(data->context, data->texcoord_index, 0, sizeof(PS3_Vertex), 2,
                              CELL_GCM_VERTEX_F, CELL_GCM_LOCATION_MAIN, offset + offsetof(PS3_Vertex, u));
    data->vertices_valid = SDL_TRUE;
}

/* Returns SDL_FALSE if nothing would be drawn */
static SDL_bool PS3_SetDrawState(PS3_RenderData *data, const SDL_RenderCommand *cmd, PS3_Shader shader)
{
    if (data->drawstate.surface_dirty) {
        PS3_SetSurface(data);
    }
    if (data->drawstate.viewport_dirty) {
        PS3_SetViewportTransform(data);
    }
    if (data->drawstate.scissor_dirty) {
        PS3_SetScissor(data);
    }
    if (data->drawstate.scissor_empty) {
        return SDL_FALSE;
    }

    PS3_SetBlendMode(data, cmd->data.draw.blend);
    if (!data->vertices_valid) {
        PS3_SetVertexArrays(data);
    }

    if (data->need_barrier) {
        /* Wait for texture updates and drawing into textures that may be read */
        PS3_Barrier(data);
        cellGcmSetInvalidateTextureCache(data->context, CELL_GCM_INVALIDATE_TEXTURE);
        data->need_barrier = SDL_FALSE;
    }

    if (data->drawstate.shader != (int)shader) {
        /* The programs are in RSX local memory */
        cellGcmSetFragmentProgram(data->context, data->fragment_programs[shader], data->fragment_offsets[shader]);
        data->drawstate.shader = shader;
    }
    if (shader != PS3_SHADER_SOLID) {
        PS3_BindTexture(data, cmd->data.draw.texture);
    }

    data->drawn_since_barrier = SDL_TRUE;
    return SDL_TRUE;
}

static void PS3_Clear(PS3_RenderData *data, const SDL_RenderCommand *cmd)
{
    SDL_Rect rect;
    const Uint32 color = ((Uint32)cmd->data.color.a << 24) | ((Uint32)cmd->data.color.r << 16) |
                         ((Uint32)cmd->data.color.g << 8) | cmd->data.color.b;

    if (data->drawstate.surface_dirty) {
        PS3_SetSurface(data);
    }

    /* The clear ignores the viewport and clip rect, but not the window area */
    if (data->drawstate.target) {
        rect.x = rect.y = 0;
        PS3_GetSurfaceSize(data, &rect.w, &rect.h);
    } else {
        rect = data->output;
    }
    PS3_SetScissorRect(data, &rect);
    data->drawstate.scissor_dirty = SDL_TRUE;

    cellGcmSetClearColor(data->context, color);
    cellGcmSetClearSurface(data->context, CELL_GCM_CLEAR_R | CELL_GCM_CLEAR_G | CELL_GCM_CLEAR_B | CELL_GCM_CLEAR_A);
    data->drawn_since_barrier = SDL_TRUE;
}

static void PS3_Draw(PS3_RenderData *data, Uint8 primitive, size_t first, size_t count)
{
    cellGcmSetDrawArrays(data->context, primitive, (Uint32)(first / sizeof(PS3_Vertex)), (Uint32)count);
}

/* Has the RSX convert rows of an update, in another format than the texture
   is kept in: the rows, as they are in the streaming buffer, are drawn into
   the texture (a render target, or one kept in ARGB8888 for a format the
   RSX can't read) as a texture 'gcm' read by 'shader', unblended and
   unfiltered, with texture coordinates from 0, 0 to u, v. The state the
   queued draws need is set again afterwards. */
static SDL_bool PS3_DrawInto(PS3_RenderData *data, const PS3_Surface *surface, PS3_Shader shader, const CellGcmTexture *gcm,
                             int x, int y, int w, int h, float u0, float v0, float u1, float v1)
{
    const Uint32 current_vertices = data->vertices_offset;
    const SDL_Color white = { 255, 255, 255, 255 };
    PS3_Vertex *verts;
    Uint32 verts_offset;
    SDL_Rect rect;
    float transform[4], xy[8], uv[8];

    verts = (PS3_Vertex *)PS3_AllocStream(data, 4 * sizeof(PS3_Vertex), &verts_offset);
    if (!verts) {
        return SDL_FALSE;
    }
    xy[0] = xy[6] = (float)x;
    xy[1] = xy[3] = (float)y;
    xy[2] = xy[4] = (float)(x + w);
    xy[5] = xy[7] = (float)(y + h);
    uv[0] = uv[6] = u0;
    uv[1] = uv[3] = v0;
    uv[2] = uv[4] = u1;
    uv[5] = uv[7] = v1;
    PS3_SetQuad(verts, xy, uv, white);

    /* Draws before may still read the surface, or write what's read */
    if (data->drawn_since_barrier) {
        PS3_Barrier(data);
    }

    /* The surface, with no viewport offset, clipped to the area */
    PS3_SetSurfaceTo(data, surface);
    data->drawstate.surface_dirty = SDL_TRUE;
    transform[0] = 2.0f / surface->w;
    transform[1] = 2.0f / surface->h;
    transform[2] = -1.0f;
    transform[3] = -1.0f;
    cellGcmSetVertexProgramParameter(data->context, data->transform_param, transform);
    rect.x = x;
    rect.y = y;
    rect.w = w;
    rect.h = h;
    PS3_SetScissorRect(data, &rect);
    PS3_SetBlendMode(data, SDL_BLENDMODE_NONE);

    if (data->drawstate.shader != (int)shader) {
        cellGcmSetFragmentProgram(data->context, data->fragment_programs[shader], data->fragment_offsets[shader]);
        data->drawstate.shader = shader;
    }
    cellGcmSetInvalidateTextureCache(data->context, CELL_GCM_INVALIDATE_TEXTURE);
    PS3_SetTextureUnit(data, 0, gcm, CELL_GCM_TEXTURE_NEAREST);
    data->drawstate.texture = NULL;

    cellGcmSetInvalidateVertexCache(data->context);
    data->vertices_offset = verts_offset;
    PS3_SetVertexArrays(data);
    data->vertices_offset = current_vertices;
    data->vertices_valid = SDL_FALSE;
    cellGcmSetDrawArrays(data->context, CELL_GCM_PRIMITIVE_QUADS, 0, 4);

    /* Draws after may read the target */
    data->drawn_since_barrier = SDL_TRUE;
    data->need_barrier = SDL_TRUE;
    data->drawstate.viewport_dirty = SDL_TRUE;
    data->drawstate.scissor_dirty = SDL_TRUE;
    return SDL_TRUE;
}

static SDL_bool PS3_DrawIntoTexture(PS3_RenderData *data, SDL_Texture *target, PS3_Shader shader, const CellGcmTexture *gcm,
                                    int x, int y, int w, int h, float u, float v)
{
    PS3_Surface surface;

    PS3_GetTextureSurface(target, &surface);
    return PS3_DrawInto(data, &surface, shader, gcm, x, y, w, h, 0.0f, 0.0f, u, v);
}

static PS3_Shader PS3_GetShader(const SDL_RenderCommand *cmd)
{
    SDL_Texture *texture = cmd->data.draw.texture;
    const PS3_TextureData *texdata;

    if (!texture) {
        return PS3_SHADER_SOLID;
    }
    texdata = (const PS3_TextureData *)texture->driverdata;
    if (texdata->yuv) {
        const int mode = (int)SDL_GetYUVConversionModeForResolution(texture->w, texture->h);
        return (PS3_Shader)((texdata->yuv->num_views == 3 ? PS3_SHADER_YUV3_JPEG : PS3_SHADER_YUV2_JPEG) + mode);
    }
    return PS3_SHADER_TEXTURE;
}

/* The primitive a draw command's vertices make */
static Uint8 PS3_GetPrimitive(const SDL_RenderCommand *cmd)
{
    switch (cmd->command) {
    case SDL_RENDERCMD_DRAW_POINTS:
        return CELL_GCM_PRIMITIVE_POINTS;
    case SDL_RENDERCMD_DRAW_LINES:
        return (cmd->data.draw.count > 2) ? CELL_GCM_PRIMITIVE_LINE_STRIP : CELL_GCM_PRIMITIVE_LINES;
    case SDL_RENDERCMD_FILL_RECTS:
    case SDL_RENDERCMD_COPY:
    case SDL_RENDERCMD_COPY_EX:
        return CELL_GCM_PRIMITIVE_QUADS;
    default:
        return CELL_GCM_PRIMITIVE_TRIANGLES;
    }
}

/* Merges the following draws of the same primitive and state into this one,
   returning the last command merged; their vertices are consecutive. Draw
   color changes in between don't matter, the color is in the vertices. */
static SDL_RenderCommand *PS3_MergeCommands(SDL_RenderCommand *cmd, size_t *count)
{
    const Uint8 primitive = PS3_GetPrimitive(cmd);
    SDL_RenderCommand *last = cmd;
    SDL_RenderCommand *next = cmd->next;

    *count = cmd->data.draw.count;
    if (primitive == CELL_GCM_PRIMITIVE_LINE_STRIP) {
        return last; /* a strip can't continue with another one */
    }
    for (; next; next = next->next) {
        if (next->command == SDL_RENDERCMD_SETDRAWCOLOR || next->command == SDL_RENDERCMD_NO_OP) {
            continue;
        }
        if (next->command == SDL_RENDERCMD_SETVIEWPORT || next->command == SDL_RENDERCMD_SETCLIPRECT ||
            next->command == SDL_RENDERCMD_CLEAR ||
            PS3_GetPrimitive(next) != primitive ||
            next->data.draw.texture != cmd->data.draw.texture ||
            next->data.draw.blend != cmd->data.draw.blend) {
            break;
        }
        *count += next->data.draw.count;
        last = next;
    }
    return last;
}

static int PS3_RunCommandQueue(SDL_Renderer *renderer, SDL_RenderCommand *cmd, void *vertices, size_t vertsize)
{
    PS3_RenderData *data = (PS3_RenderData *)renderer->driverdata;

    /* A fullscreen window can change the video mode without changing its
       size, so this is checked every time */
    PS3_CheckDisplayMode(renderer);
    if (!data->screen_pixels[0]) {
        return SDL_SetError("No screen buffers for the video mode");
    }

    PS3_ReclaimMemory(data);

    if (vertsize > 0) {
        Uint32 offset;
        void *verts = PS3_AllocStream(data, (Uint32)vertsize, &offset);

        if (!verts) {
            return SDL_SetError("Too many vertices");
        }
        SDL_memcpy(verts, vertices, vertsize);
        cellGcmSetInvalidateVertexCache(data->context);
        data->vertices_offset = offset;
        data->vertices_valid = SDL_FALSE;
    }

    while (cmd) {
        switch (cmd->command) {
        case SDL_RENDERCMD_SETDRAWCOLOR:
            break; /* the color is in the vertices */

        case SDL_RENDERCMD_SETVIEWPORT:
            if (SDL_memcmp(&data->drawstate.viewport, &cmd->data.viewport.rect, sizeof(SDL_Rect)) != 0) {
                data->drawstate.viewport = cmd->data.viewport.rect;
                data->drawstate.viewport_dirty = SDL_TRUE;
                data->drawstate.scissor_dirty = SDL_TRUE;
            }
            break;

        case SDL_RENDERCMD_SETCLIPRECT:
            if (data->drawstate.cliprect_enabled != cmd->data.cliprect.enabled ||
                SDL_memcmp(&data->drawstate.cliprect, &cmd->data.cliprect.rect, sizeof(SDL_Rect)) != 0) {
                data->drawstate.cliprect_enabled = cmd->data.cliprect.enabled;
                data->drawstate.cliprect = cmd->data.cliprect.rect;
                data->drawstate.scissor_dirty = SDL_TRUE;
            }
            break;

        case SDL_RENDERCMD_CLEAR:
            PS3_Clear(data, cmd);
            break;

        case SDL_RENDERCMD_DRAW_POINTS:
        case SDL_RENDERCMD_DRAW_LINES:
        case SDL_RENDERCMD_FILL_RECTS:
        case SDL_RENDERCMD_COPY:
        case SDL_RENDERCMD_COPY_EX:
        case SDL_RENDERCMD_GEOMETRY:
        {
            size_t count;
            SDL_RenderCommand *last = PS3_MergeCommands(cmd, &count);
            if (PS3_SetDrawState(data, cmd, PS3_GetShader(cmd))) {
                PS3_Draw(data, PS3_GetPrimitive(cmd), cmd->data.draw.first, count);
            }
            cmd = last;
            break;
        }

        case SDL_RENDERCMD_NO_OP:
            break;
        }

        cmd = cmd->next;
    }

    /* The streaming buffer space is free once the RSX passed this */
    PS3_EmitFence(data);
    cellGcmFlush(data->context);
    return 0;
}

/* Copies rows read back to where the caller wants them. The SPUs write whole
   16 byte blocks, and rows the same distance apart in one run, gaps and
   all, so they're used only when that writes nothing but the rows. */
static void PS3_CopyRowsOut(PS3_RenderData *data, Uint8 *dst, int dst_pitch,
                            const Uint8 *src, Uint32 src_pitch, Uint32 row_bytes, int rows)
{
    int i;

    if (dst_pitch > 0 && (row_bytes & 15) == 0 &&
        ((Uint32)dst_pitch != src_pitch || (Uint32)dst_pitch == row_bytes) &&
        PS3_SPUCanAccess(dst, (size_t)dst_pitch * (Uint32)(rows - 1) + row_bytes)) {
        PS3_CopyRows(data, dst, (Uint32)dst_pitch, src, (int)src_pitch, row_bytes, rows);
        return;
    }
    for (i = 0; i < rows; ++i) {
        SDL_memcpy(dst, src, row_bytes);
        src += src_pitch;
        dst += dst_pitch;
    }
}

/* The texture remap for what a slot gets (PS3_GetPackLayout()), from a
   source without alpha if 'opaque' */
static Uint32 PS3_GetSlotRemap(int slot, SDL_bool opaque, int output)
{
    Uint32 op = CELL_GCM_TEXTURE_REMAP_REMAP, from = CELL_GCM_TEXTURE_REMAP_FROM_A;

    switch (slot) {
    case PS3_SLOT_A:
        op = opaque ? CELL_GCM_TEXTURE_REMAP_ONE : CELL_GCM_TEXTURE_REMAP_REMAP;
        break;
    case PS3_SLOT_R:
        from = CELL_GCM_TEXTURE_REMAP_FROM_R;
        break;
    case PS3_SLOT_G:
        from = CELL_GCM_TEXTURE_REMAP_FROM_G;
        break;
    case PS3_SLOT_B:
        from = CELL_GCM_TEXTURE_REMAP_FROM_B;
        break;
    case PS3_SLOT_ZERO:
        op = CELL_GCM_TEXTURE_REMAP_ZERO;
        break;
    case PS3_SLOT_ONES:
        op = CELL_GCM_TEXTURE_REMAP_ONE;
        break;
    case PS3_SLOT_KEEP:
        op = CELL_GCM_TEXTURE_REMAP_ZERO; /* not written: see PS3_ReadPixelsWithRSX() */
        break;
    default: /* PS3_SLOT_RAW: the padding byte, in the source's alpha */
        break;
    }
    /* Outputs: alpha, red, green, blue */
    return (op << (8 + 2 * output)) | (from << (2 * output));
}

/* Pixels read back in another format than the surface's: the RSX draws
   them into main memory in that format, as fragment programs pack them.
   Returns 1 when done, 0 when it can't do the format, -1 on errors. */
static int PS3_ReadPixelsWithRSX(PS3_RenderData *data, const PS3_Surface *source, Uint32 source_format,
                                 const SDL_Rect *rect, Uint32 format, void *pixels, int pitch)
{
    const SDL_bool opaque = SDL_ISPIXELFORMAT_ALPHA(source_format) ? SDL_FALSE : SDL_TRUE;
    PS3_PackLayout pack;
    PS3_Shader shader;
    PS3_Surface out;
    CellGcmTexture gcm;
    Uint32 remap = 0, row_bytes, color_mask = 0;
    int texels, i;
    float span;
    void *io;

    if (!PS3_GetPackLayout(source_format, format, &pack)) {
        return 0;
    }
    switch (pack.kind) {
    case PS3_PACK_BYTES32:
        shader = PS3_SHADER_TEXTURE;
        texels = rect->w;
        span = (float)texels;
        break;
    case PS3_PACK_BYTES24:
        shader = PS3_SHADER_PACK24;
        texels = (rect->w * 3 + 3) / 4;
        span = (float)texels; /* the program works out which pixels it takes */
        break;
    case PS3_PACK_16:
        if (pack.bits[0] == 0 && pack.bits[1] == 5 && pack.bits[2] == 6 && pack.bits[3] == 5) {
            shader = PS3_SHADER_PACK16_0565;
        } else if (pack.bits[0] == 1 && pack.bits[1] == 5 && pack.bits[2] == 5 && pack.bits[3] == 5) {
            shader = PS3_SHADER_PACK16_1555;
        } else if (pack.bits[0] == 5 && pack.bits[1] == 5 && pack.bits[2] == 5 && pack.bits[3] == 1) {
            shader = PS3_SHADER_PACK16_5551;
        } else if (pack.bits[0] == 4 && pack.bits[1] == 4 && pack.bits[2] == 4 && pack.bits[3] == 4) {
            shader = PS3_SHADER_PACK16_4444;
        } else {
            return 0;
        }
        texels = (rect->w + 1) / 2;
        span = (float)(texels * 2);
        break;
    case PS3_PACK_8:
        if (pack.bits[0] != 0 || pack.bits[1] != 3 || pack.bits[2] != 3 || pack.bits[3] != 2) {
            return 0;
        }
        shader = PS3_SHADER_PACK8_0332;
        texels = (rect->w + 3) / 4;
        span = (float)(texels * 4);
        break;
    default:
        shader = PS3_SHADER_PACK_ARGB2101010;
        texels = rect->w;
        span = (float)texels;
        break;
    }
    for (i = 0; i < 4; ++i) {
        if (pack.kind == PS3_PACK_BYTES24) {
            /* Bytes 0 to 2 come from red, green and blue */
            remap |= PS3_GetSlotRemap((i == 0) ? PS3_SLOT_ZERO : pack.slots[i - 1], opaque, i);
        } else {
            remap |= PS3_GetSlotRemap(pack.slots[i], opaque, i);
        }
    }

    out.location = CELL_GCM_LOCATION_MAIN;
    out.pitch = ((Uint32)texels * 4 + PS3_PITCH_ALIGN - 1) & ~(PS3_PITCH_ALIGN - 1);
    out.w = texels;
    out.h = rect->h;
    out.swizzled = SDL_FALSE;
    io = PS3_AllocIOMemory(data, out.pitch * (Uint32)rect->h);
    if (!io) {
        SDL_OutOfMemory();
        return -1;
    }
    if (cellGcmAddressToOffset(io, &out.offset) != CELL_OK) {
        PS3_FreeIOMemory(data, io);
        SDL_SetError("cellGcmAddressToOffset() failed");
        return -1;
    }
    row_bytes = (Uint32)rect->w * SDL_BYTESPERPIXEL(format);

    /* A padding byte SDL leaves as it was: the caller's pixels go first
       where the RSX draws, and it doesn't write that byte */
    if (pack.kind == PS3_PACK_BYTES32) {
        static const Uint32 masks[4] = {
            CELL_GCM_COLOR_MASK_A, CELL_GCM_COLOR_MASK_R, CELL_GCM_COLOR_MASK_G, CELL_GCM_COLOR_MASK_B
        };
        for (i = 0; i < 4; ++i) {
            if (pack.slots[i] != PS3_SLOT_KEEP) {
                color_mask |= masks[i];
            }
        }
        if (color_mask != (masks[0] | masks[1] | masks[2] | masks[3])) {
            PS3_CopyRows(data, (Uint8 *)io, out.pitch, (const Uint8 *)pixels, pitch, row_bytes, rect->h);
            cellGcmSetColorMask(data->context, color_mask);
        } else {
            color_mask = 0;
        }
    }

    /* The source as a texture, its coordinates in texels */
    PS3_SetupGcmTexture(&gcm, CELL_GCM_TEXTURE_A8R8G8B8, remap, source->w, source->h,
                        source->location, source->pitch, source->offset);
    gcm.format |= CELL_GCM_TEXTURE_UN;
    if (!PS3_DrawInto(data, &out, shader, &gcm, 0, 0, texels, rect->h,
                      (float)rect->x, (float)rect->y, (float)rect->x + span, (float)(rect->y + rect->h))) {
        if (color_mask) {
            cellGcmSetColorMask(data->context, CELL_GCM_COLOR_MASK_B | CELL_GCM_COLOR_MASK_G | CELL_GCM_COLOR_MASK_R | CELL_GCM_COLOR_MASK_A);
        }
        PS3_FreeIOMemory(data, io);
        SDL_SetError("Out of streaming memory");
        return -1;
    }
    if (color_mask) {
        cellGcmSetColorMask(data->context, CELL_GCM_COLOR_MASK_B | CELL_GCM_COLOR_MASK_G | CELL_GCM_COLOR_MASK_R | CELL_GCM_COLOR_MASK_A);
    }
    PS3_Barrier(data);
    PS3_WaitFence(data, PS3_EmitFence(data));

    PS3_CopyRowsOut(data, (Uint8 *)pixels, pitch, (const Uint8 *)io, out.pitch, row_bytes, rect->h);
    PS3_FreeIOMemory(data, io);
    return 1;
}

static int PS3_RenderReadPixels(SDL_Renderer *renderer, const SDL_Rect *rect,
                                Uint32 format, void *pixels, int pitch)
{
    PS3_RenderData *data = (PS3_RenderData *)renderer->driverdata;
    SDL_Texture *target = data->drawstate.target;
    PS3_Surface source;
    Uint32 src_format, dst_pitch, dst_offset;
    SDL_Rect src_rect = *rect;
    int status;
    void *dst;

    /* The rect is already adjusted for the viewport, but not for the window position */
    if (target) {
        PS3_GetTextureSurface(target, &source);
        src_format = ((const PS3_TextureData *)target->driverdata)->storage_format;
    } else {
        source.location = CELL_GCM_LOCATION_LOCAL;
        source.offset = data->screen_offsets[data->current_screen];
        source.pitch = data->screen_pitch;
        source.w = data->screen_w;
        source.h = data->screen_h;
        source.swizzled = SDL_FALSE;
        src_format = SDL_PIXELFORMAT_ARGB8888;
        src_rect.x += data->output.x;
        src_rect.y += data->output.y;
    }
    if (src_rect.x < 0 || src_rect.x + src_rect.w > source.w ||
        src_rect.y < 0 || src_rect.y + src_rect.h > source.h) {
        return SDL_SetError("Tried to read outside of surface bounds");
    }
    if (src_rect.w <= 0 || src_rect.h <= 0) {
        return 0;
    }

    if (format != src_format) {
        status = PS3_ReadPixelsWithRSX(data, &source, src_format, &src_rect, format, pixels, pitch);
        if (status != 0) {
            return (status < 0) ? -1 : 0;
        }
    }

    /* The CPU reads local memory very slowly, so the RSX copies the pixels to
       main memory; that also waits for it to finish drawing them */
    dst_pitch = ((Uint32)src_rect.w * 4 + PS3_PITCH_ALIGN - 1) & ~(PS3_PITCH_ALIGN - 1);
    dst = PS3_AllocIOMemory(data, dst_pitch * (Uint32)src_rect.h);
    if (!dst) {
        return SDL_OutOfMemory();
    }
    if (cellGcmAddressToOffset(dst, &dst_offset) != CELL_OK) {
        PS3_FreeIOMemory(data, dst);
        return SDL_SetError("cellGcmAddressToOffset() failed");
    }

    PS3_Barrier(data);
    cellGcmSetTransferImage(data->context,
                            source.location == CELL_GCM_LOCATION_LOCAL ? CELL_GCM_TRANSFER_LOCAL_TO_MAIN : CELL_GCM_TRANSFER_MAIN_TO_MAIN,
                            dst_offset, dst_pitch, 0, 0,
                            source.offset, source.pitch, src_rect.x, src_rect.y, src_rect.w, src_rect.h, 4);
    PS3_Barrier(data);
    PS3_WaitFence(data, PS3_EmitFence(data));

    if (format == src_format) {
        PS3_CopyRowsOut(data, (Uint8 *)pixels, pitch, (const Uint8 *)dst, dst_pitch, (Uint32)src_rect.w * 4, src_rect.h);
        status = 0;
    } else {
        /* Formats that aren't RGB, which SDL_ConvertPixels() takes */
        status = PS3_ConvertPixels(src_rect.w, src_rect.h, src_format, dst, (int)dst_pitch, format, pixels, pitch, SDL_TRUE);
    }
    PS3_FreeIOMemory(data, dst);
    return status;
}

static void PS3_WaitFlip(void)
{
    while (cellGcmGetFlipStatus() != 0) {
        sys_timer_usleep(200);
    }
    cellGcmResetFlipStatus();
}

static int PS3_RenderPresent(SDL_Renderer *renderer)
{
    PS3_RenderData *data = (PS3_RenderData *)renderer->driverdata;

    if (!data->screen_pixels[0]) {
        return SDL_SetError("No screen buffers for the video mode");
    }

    PS3_ReclaimMemory(data);

    /* Stay at most a frame ahead of the display */
    if (data->first_flip) {
        cellGcmResetFlipStatus();
        data->first_flip = SDL_FALSE;
    } else {
        PS3_WaitFlip();
    }

    PS3_EmitFence(data);
    cellGcmSetFlip(data->context, (Uint8)data->current_screen);
    PS3_SetDisplayedBuffer(data->current_screen, data->screen_offsets[data->current_screen]);
    cellGcmFlush(data->context);

    /* Don't draw into the other display buffer until this flip happened */
    cellGcmSetWaitFlip(data->context);

    data->current_screen = (data->current_screen + 1) % PS3_NUM_SCREENS;
    PS3_ResetState(data);
    return 0;
}

static int PS3_SetVSync(SDL_Renderer *renderer, const int vsync)
{
    cellGcmSetFlipMode(vsync ? CELL_GCM_DISPLAY_VSYNC : CELL_GCM_DISPLAY_HSYNC);
    if (vsync) {
        renderer->info.flags |= SDL_RENDERER_PRESENTVSYNC;
    } else {
        renderer->info.flags &= ~SDL_RENDERER_PRESENTVSYNC;
    }
    return 0;
}

/* Setup */

static int PS3_InitShaders(PS3_RenderData *data)
{
    static unsigned char *fragment_binaries[PS3_NUM_SHADERS] = {
        PS3_FS_Solid, PS3_FS_Texture,
        PS3_FS_YUV3_JPEG, PS3_FS_YUV3_BT601, PS3_FS_YUV3_BT709,
        PS3_FS_YUV2_JPEG, PS3_FS_YUV2_BT601, PS3_FS_YUV2_BT709,
        PS3_FS_RGB24, PS3_FS_BGR24, PS3_FS_RGB332, PS3_FS_ARGB2101010,
        PS3_FS_PACK16_0565, PS3_FS_PACK16_1555, PS3_FS_PACK16_5551, PS3_FS_PACK16_4444,
        PS3_FS_PACK8_0332, PS3_FS_PACK_ARGB2101010, PS3_FS_PACK24
    };
    CGparameter param;
    Uint32 ucode_size;
    void *ucode;
    int i;

    data->vertex_program = (CGprogram)(void *)PS3_VS_Main;
    cellGcmCgInitProgram(data->vertex_program);
    cellGcmCgGetUCode(data->vertex_program, &data->vertex_ucode, &ucode_size);

    data->transform_param = cellGcmCgGetNamedParameter(data->vertex_program, "Transform");
    if (!data->transform_param) {
        return SDL_SetError("Vertex program has no transform");
    }
    param = cellGcmCgGetNamedParameter(data->vertex_program, "position");
    data->position_index = param ? (Uint8)(cellGcmCgGetParameterResource(data->vertex_program, param) - CG_ATTR0) : 0;
    param = cellGcmCgGetNamedParameter(data->vertex_program, "color");
    data->color_index = param ? (Uint8)(cellGcmCgGetParameterResource(data->vertex_program, param) - CG_ATTR0) : 3;
    param = cellGcmCgGetNamedParameter(data->vertex_program, "texcoord");
    data->texcoord_index = param ? (Uint8)(cellGcmCgGetParameterResource(data->vertex_program, param) - CG_ATTR0) : 8;

    /* The RSX runs fragment programs from its memory */
    for (i = 0; i < PS3_NUM_SHADERS; ++i) {
        data->fragment_programs[i] = (CGprogram)(void *)fragment_binaries[i];
        cellGcmCgInitProgram(data->fragment_programs[i]);
        cellGcmCgGetUCode(data->fragment_programs[i], &ucode, &ucode_size);
        data->fragment_ucode[i] = rsxMemalign(64, ucode_size);
        if (!data->fragment_ucode[i]) {
            return SDL_SetError("Out of RSX memory for the shaders");
        }
        SDL_memcpy(data->fragment_ucode[i], ucode, ucode_size);
        if (cellGcmAddressToOffset(data->fragment_ucode[i], &data->fragment_offsets[i]) != CELL_OK) {
            return SDL_SetError("cellGcmAddressToOffset() failed");
        }
    }
    return 0;
}

/* Puts the RSX in the state the renderer expects. Flipping resets the RSX
   state, so this happens after every flip too; the target, viewport and clip
   rect are kept, but everything is sent again. */
static void PS3_ResetState(PS3_RenderData *data)
{
    int i;

    cellGcmSetColorMask(data->context, CELL_GCM_COLOR_MASK_B | CELL_GCM_COLOR_MASK_G | CELL_GCM_COLOR_MASK_R | CELL_GCM_COLOR_MASK_A);
    cellGcmSetColorMaskMrt(data->context, 0);
    cellGcmSetDepthTestEnable(data->context, CELL_GCM_FALSE);
    cellGcmSetDepthMask(data->context, CELL_GCM_FALSE);
    cellGcmSetStencilTestEnable(data->context, CELL_GCM_FALSE);
    cellGcmSetAlphaTestEnable(data->context, CELL_GCM_FALSE);
    cellGcmSetCullFaceEnable(data->context, CELL_GCM_FALSE);
    cellGcmSetShadeMode(data->context, CELL_GCM_SMOOTH);
    cellGcmSetFrontPolygonMode(data->context, CELL_GCM_POLYGON_MODE_FILL);
    cellGcmSetBackPolygonMode(data->context, CELL_GCM_POLYGON_MODE_FILL);
    cellGcmSetPointSize(data->context, 1.0f);
    cellGcmSetBlendEnable(data->context, CELL_GCM_FALSE);

    for (i = 0; i < 16; ++i) {
        cellGcmSetVertexDataArray(data->context, (Uint8)i, 0, 0, 0, CELL_GCM_VERTEX_F, CELL_GCM_LOCATION_LOCAL, 0);
    }
    cellGcmSetVertexProgram(data->context, data->vertex_program, data->vertex_ucode);

    data->drawstate.surface_dirty = SDL_TRUE;
    data->drawstate.viewport_dirty = SDL_TRUE;
    data->drawstate.scissor_dirty = SDL_TRUE;
    data->drawstate.blend_valid = SDL_FALSE;
    data->drawstate.shader = -1;
    data->drawstate.texture = NULL;
    data->vertices_valid = SDL_FALSE;
}

static void PS3_FreeScreens(PS3_RenderData *data)
{
    int i;

    if (data->screen_pixels[0]) {
        PS3_SetDisplayedBuffer(-1, 0);
    }
    for (i = 0; i < PS3_NUM_SCREENS; ++i) {
        if (data->screen_pixels[i]) {
            PS3_FreeMemoryNow(data, data->screen_pixels[i], SDL_TRUE, data->screen_tiles[i]);
            data->screen_pixels[i] = NULL;
            data->screen_tiles[i] = PS3_NO_TILE;
        }
    }
}

/* Allocates the display buffers in RSX local memory, all tiled or all linear
   so they have the same pitch */
static SDL_bool PS3_AllocScreens(PS3_RenderData *data, const SDL_DisplayMode *mode, SDL_bool tiled)
{
    int i;

    for (i = 0; i < PS3_NUM_SCREENS; ++i) {
        data->screen_pixels[i] = PS3_AllocSurfaceMemory(data, (Uint32)mode->w * 4, (Uint32)mode->h, tiled,
                                                        &data->screen_pitch, &data->screen_tiles[i]);
        if (!data->screen_pixels[i] || (data->screen_tiles[i] != PS3_NO_TILE) != tiled ||
            cellGcmAddressToOffset(data->screen_pixels[i], &data->screen_offsets[i]) != CELL_OK ||
            cellGcmSetDisplayBuffer(i, data->screen_offsets[i], data->screen_pitch, mode->w, mode->h) != CELL_OK) {
            PS3_FreeScreens(data);
            return SDL_FALSE;
        }
        SDL_memset(data->screen_pixels[i], 0, (size_t)mode->h * data->screen_pitch);
    }
    return SDL_TRUE;
}

/* When the video mode changes (with a fullscreen window), the screens are
   allocated again in its size, and the display pitch set to theirs */
static void PS3_CheckDisplayMode(SDL_Renderer *renderer)
{
    PS3_RenderData *data = (PS3_RenderData *)renderer->driverdata;
    SDL_VideoDisplay *display = renderer->window ? SDL_GetDisplayForWindow(renderer->window) : NULL;
    const SDL_DisplayMode *mode;

    if (!display) {
        return;
    }
    mode = &display->current_mode;
    if (mode->w == data->screen_w && mode->h == data->screen_h && data->screen_pixels[0]) {
        return;
    }

    /* Wait for everything, flips included, before freeing the screens */
    PS3_WaitFence(data, PS3_EmitFence(data));
    PS3_FreeScreens(data);
    data->screen_w = mode->w;
    data->screen_h = mode->h;
    data->current_screen = 0;
    data->first_flip = SDL_TRUE;
    if (!PS3_AllocScreens(data, mode, SDL_TRUE) && !PS3_AllocScreens(data, mode, SDL_FALSE)) {
        SDL_SetError("Out of RSX memory for the screen buffers");
    } else {
        PS3_SetDisplayPitch(display, data->screen_pitch);
    }
    PS3_ResetState(data);
    PS3_UpdateOutputArea(renderer);
}

static void PS3_DestroyRenderer(SDL_Renderer *renderer)
{
    PS3_RenderData *data = (PS3_RenderData *)renderer->driverdata;
    int i;

    if (data) {
        if (data->fence_label) {
            /* Wait for everything, flips included, before freeing memory */
            PS3_WaitFence(data, PS3_EmitFence(data));
        }
        PS3_StopSPUs(data);
        PS3_FreePendingMemory(data, SDL_TRUE);
        PS3_DestroyPools(data);
        for (i = 0; i < PS3_NUM_SHADERS; ++i) {
            if (data->fragment_ucode[i]) {
                rsxFree(data->fragment_ucode[i]);
            }
        }
        PS3_FreeScreens(data);
        SDL_free(data);
        renderer->driverdata = NULL;
    }
}

static int PS3_CreateRenderer(SDL_Renderer *renderer, SDL_Window *window, Uint32 flags)
{
    PS3_RenderData *data;
    SDL_VideoDisplay *display = SDL_GetDisplayForWindow(window);
    SDL_VideoDevice *device = SDL_GetVideoDevice();
    const SDL_DisplayMode *mode;
    const char *hint;
    int i;

    if (!display || !device || SDL_strcmp(device->name, "ps3") != 0) {
        return SDL_SetError("The PS3 renderer needs the PS3 video driver");
    }
    mode = &display->current_mode;

    data = (PS3_RenderData *)SDL_calloc(1, sizeof(*data));
    if (!data) {
        return SDL_OutOfMemory();
    }
    renderer->driverdata = data;
    for (i = 0; i < PS3_NUM_SCREENS; ++i) {
        data->screen_tiles[i] = PS3_NO_TILE;
    }

    data->context = ((SDL_DeviceData *)device->driverdata)->gcm_context;
    data->screen_w = mode->w;
    data->screen_h = mode->h;
    data->current_screen = 0;
    data->first_flip = SDL_TRUE;

    /* Nothing else uses the labels, and the RSX is idle */
    data->fence_label = (volatile Uint32 *)cellGcmGetLabelAddress(PS3_LABEL_FENCE);
    *data->fence_label = 0;
    *(volatile Uint32 *)cellGcmGetLabelAddress(PS3_LABEL_BARRIER) = 0;

    data->free_tiles = PS3_GetFreeTiles();
    if (!PS3_AllocScreens(data, mode, SDL_TRUE) && !PS3_AllocScreens(data, mode, SDL_FALSE)) {
        PS3_DestroyRenderer(renderer);
        return SDL_SetError("Out of RSX memory for the screen buffers");
    }
    if (PS3_SetDisplayPitch(display, data->screen_pitch) < 0) {
        PS3_DestroyRenderer(renderer);
        return -1;
    }

    data->stream = (Uint8 *)PS3_AllocIOMemory(data, PS3_STREAM_SIZE);
    if (!data->stream || cellGcmAddressToOffset(data->stream, &data->stream_offset) != CELL_OK) {
        PS3_DestroyRenderer(renderer);
        return SDL_SetError("Out of memory for the streaming buffer");
    }

    if (PS3_InitShaders(data) < 0) {
        PS3_DestroyRenderer(renderer);
        return -1;
    }

    PS3_ResetState(data);

    renderer->WindowEvent = PS3_WindowEvent;
    renderer->GetOutputSize = PS3_GetOutputSize;
    renderer->SupportsBlendMode = PS3_SupportsBlendMode;
    renderer->CreateTexture = PS3_CreateTexture;
    renderer->SupportsTextureFormat = PS3_SupportsTextureFormat; /* SDL3-MERGE: fork addition, see PS3_SupportsTextureFormat() */
    renderer->UpdateTexture = PS3_UpdateTexture;
    renderer->UpdateTextureYUV = PS3_UpdateTextureYUV;
    renderer->UpdateTextureNV = PS3_UpdateTextureNV;
    renderer->LockTexture = PS3_LockTexture;
    renderer->UnlockTexture = PS3_UnlockTexture;
    renderer->SetTextureScaleMode = PS3_SetTextureScaleMode;
    renderer->SetRenderTarget = PS3_SetRenderTarget;
    renderer->QueueSetViewport = PS3_QueueNoOp;
    renderer->QueueSetDrawColor = PS3_QueueNoOp;
    renderer->QueueDrawPoints = PS3_QueueDrawPoints;
    renderer->QueueDrawLines = PS3_QueueDrawLines;
    renderer->QueueFillRects = PS3_QueueFillRects;
    renderer->QueueCopy = PS3_QueueCopy;
    renderer->QueueCopyEx = PS3_QueueCopyEx;
    renderer->QueueGeometry = PS3_QueueGeometry;
    renderer->RunCommandQueue = PS3_RunCommandQueue;
    renderer->RenderReadPixels = PS3_RenderReadPixels;
    renderer->RenderPresent = PS3_RenderPresent;
    renderer->SetVSync = PS3_SetVSync;
    renderer->DestroyTexture = PS3_DestroyTexture;
    renderer->DestroyRenderer = PS3_DestroyRenderer;
    renderer->info = PS3_RenderDriver.info;
    renderer->window = window;

    PS3_UpdateOutputArea(renderer);

    /* The SPUs start on the first large texture update. A count of 0 turned
       them off before there was a hint for that. */
    hint = SDL_GetHint(SDL_HINT_PS3_RENDER_SPUS);
    data->use_spus = SDL_GetHintBoolean(SDL_HINT_PS3_RENDER_SPU, SDL_TRUE) && !(hint && SDL_strcmp(hint, "0") == 0);

    /* Vsync decides whether flips wait for the vertical blank */
    if (!(flags & SDL_RENDERER_PRESENTVSYNC) && !SDL_GetHintBoolean(SDL_HINT_RENDER_VSYNC, SDL_TRUE)) {
        PS3_SetVSync(renderer, 0);
    } else {
        PS3_SetVSync(renderer, 1);
    }

    return 0;
}

SDL_RenderDriver PS3_RenderDriver = {
    PS3_CreateRenderer,
    {
        "PS3",
        SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC | SDL_RENDERER_TARGETTEXTURE,
        16, /* as many as SDL_RendererInfo has room for */
        { SDL_PIXELFORMAT_ARGB8888, SDL_PIXELFORMAT_RGB888,
          SDL_PIXELFORMAT_ABGR8888, SDL_PIXELFORMAT_BGR888,
          SDL_PIXELFORMAT_RGBA8888, SDL_PIXELFORMAT_BGRA8888,
          SDL_PIXELFORMAT_RGB565, SDL_PIXELFORMAT_ARGB1555, SDL_PIXELFORMAT_RGB555,
          SDL_PIXELFORMAT_ARGB4444,
          SDL_PIXELFORMAT_IYUV, SDL_PIXELFORMAT_YV12, SDL_PIXELFORMAT_NV12, SDL_PIXELFORMAT_NV21,
          SDL_PIXELFORMAT_YUY2, SDL_PIXELFORMAT_UYVY },
        PS3_MAX_TEXTURE_SIZE,
        PS3_MAX_TEXTURE_SIZE
    }
};

#endif /* SDL_VIDEO_RENDER_PS3 */

/* vi: set ts=4 sw=4 expandtab: */
