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

/* PS3 RSX renderer.

   Drawing happens in a back buffer in main memory, which is mapped into the
   RSX's IO address space. Textures live in the same kind of memory. Plain
   texture copies (no blending, no color/alpha modulation) are done by the RSX
   with a scaled image transfer; everything else is drawn by the CPU with SDL's
   software routines. Before the CPU touches memory the RSX may be using, it
   waits for the transfers the RSX still has queued, so the drawing order is
   preserved.

   The CPU reads RSX local memory very slowly, and blending and most software
   copies read the destination, so nothing the CPU draws to lives there. On
   present, the RSX copies the back buffer to one of the two display buffers
   in local memory and flips to it on vertical sync.

   Presenting doesn't wait for the RSX. It writes a fence after the frame's
   transfers, and the next frame waits for it only when the CPU needs memory
   the RSX may still be using, so the CPU and the RSX work in parallel. Present
   waits for the previous flip, so the CPU stays at most a frame ahead.

   Smaller windows are centered on the screen. */

#include "SDL_hints.h"
#include "../SDL_sysrender.h"
#include "../../video/SDL_sysvideo.h"
#include "../../video/ps3/SDL_PS3_heap.h"
#include "../../video/ps3/SDL_PS3_mm.h"
#include "../../video/ps3/SDL_PS3video.h"

#include "../software/SDL_draw.h"
#include "../software/SDL_blendfillrect.h"
#include "../software/SDL_blendline.h"
#include "../software/SDL_blendpoint.h"
#include "../software/SDL_drawline.h"
#include "../software/SDL_drawpoint.h"
#include "../software/SDL_triangle.h"

#include <cell/gcm.h>
#include <stdlib.h>
#include <sys/timer.h>

#define PS3_NUM_SCREENS 2

/* Limits of the RSX scaled image transfer */
#define PS3_TRANSFER_MAX_W 2046
#define PS3_TRANSFER_MAX_H 2047

/* Main memory is mapped for the RSX in 1 MB pages, so it's set aside in pools */
#define PS3_IO_PAGE_SIZE  (1024 * 1024)
#define PS3_POOL_SIZE     (16 * 1024 * 1024)
#define PS3_POOL_OVERHEAD 4096 /* heap bookkeeping */

typedef struct PS3_MemoryPool
{
    heap_cntrl heap;
    void *base;
    Uint32 size;
    struct PS3_MemoryPool *next;
} PS3_MemoryPool;

/* Memory to free once the RSX is done with it */
typedef struct PS3_PendingFree
{
    void *ptr;
    SDL_bool fenced; /* the RSX is done with it once it passes the last present's fence */
    struct PS3_PendingFree *next;
} PS3_PendingFree;

typedef struct
{
    CellGcmContextData *context; /* to keep track of the RSX command buffer */
    void *screen_pixels[PS3_NUM_SCREENS]; /* display buffers, in RSX local memory */
    Uint32 screen_offsets[PS3_NUM_SCREENS];
    Uint32 screen_pitch;
    int current_screen;
    SDL_bool first_flip;
    SDL_Surface *backbuffer; /* in main memory mapped for the RSX */
    Uint32 backbuffer_offset;
    PS3_MemoryPool *pools;
    PS3_PendingFree *pending_free;
    SDL_Surface *target;   /* render target texture surface, or NULL for the back buffer */
    Uint32 target_offset;
    SDL_bool gpu_pending;  /* the RSX may still be executing transfers */
    SDL_bool only_fence_pending; /* nothing was sent to the RSX since the last present's fence */
    Uint32 finish_ref;     /* last reference value sent to the RSX */
    Uint32 last_fence;     /* reference value written after the last present's transfers */
    SDL_Rect output;       /* area of the screen the window covers */
} PS3_RenderData;

typedef struct
{
    SDL_Surface *surface; /* pixels are in main memory mapped for the RSX */
    Uint32 offset;        /* RSX offset of the pixels */
} PS3_TextureData;

typedef struct GeometryFillData
{
    SDL_Point dst;
    SDL_Color color;
} GeometryFillData;

typedef struct GeometryCopyData
{
    SDL_Point src;
    SDL_Point dst;
    SDL_Color color;
} GeometryCopyData;

typedef struct
{
    const SDL_Rect *viewport;
    const SDL_Rect *cliprect;
    SDL_bool surface_cliprect_dirty;
} PS3_DrawStateCache;

static void PS3_FreeIOMemory(PS3_RenderData *data, void *ptr);

/* Frees the pending memory the RSX is done with: everything, or only what
   was pending at the last present once the RSX passed its fence */
static void PS3_FreePendingMemory(PS3_RenderData *data, SDL_bool all)
{
    PS3_PendingFree **link = &data->pending_free;

    while (*link) {
        PS3_PendingFree *entry = *link;
        if (all || entry->fenced) {
            *link = entry->next;
            PS3_FreeIOMemory(data, entry->ptr);
            SDL_free(entry);
        } else {
            link = &entry->next;
        }
    }
}

static SDL_bool PS3_FenceReached(PS3_RenderData *data)
{
    CellGcmControl volatile *ctrl = cellGcmGetControlRegister();

    return (data->last_fence != 0 && ctrl->ref == data->last_fence) ? SDL_TRUE : SDL_FALSE;
}

/* Wait until the RSX has executed everything sent so far, except for flips */
static void PS3_SyncGPU(PS3_RenderData *data)
{
    if (data->gpu_pending) {
        if (data->only_fence_pending) {
            /* Don't wait for the flip that follows the fence */
            while (!PS3_FenceReached(data)) {
                sys_timer_usleep(30);
            }
        } else {
            rsxFinish(data->context, ++data->finish_ref);
        }
        data->gpu_pending = SDL_FALSE;
        data->only_fence_pending = SDL_FALSE;
    }
    PS3_FreePendingMemory(data, SDL_TRUE);
}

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

/* Allocates main memory the RSX can access, with the 64 byte alignment it needs */
static void *PS3_AllocIOMemory(PS3_RenderData *data, Uint32 size)
{
    PS3_MemoryPool *pool;
    void *ptr;

    for (pool = data->pools; pool; pool = pool->next) {
        ptr = heapAllocateAligned(&pool->heap, size, 64);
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
    return heapAllocateAligned(&pool->heap, size, 64);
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

/* Frees memory the RSX may still be reading once it's done, without waiting for it */
static void PS3_FreeIOMemoryLater(PS3_RenderData *data, void *ptr)
{
    PS3_PendingFree *entry;

    if (data->gpu_pending) {
        entry = (PS3_PendingFree *)SDL_malloc(sizeof(*entry));
        if (entry) {
            entry->ptr = ptr;
            entry->fenced = SDL_FALSE;
            entry->next = data->pending_free;
            data->pending_free = entry;
            return;
        }
        PS3_SyncGPU(data);
    }
    PS3_FreeIOMemory(data, ptr);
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

static SDL_Surface *PS3_ActivateRenderer(SDL_Renderer *renderer)
{
    PS3_RenderData *data = (PS3_RenderData *)renderer->driverdata;

    if (data->target) {
        return data->target;
    }
    return data->backbuffer;
}

static void PS3_UpdateOutputArea(SDL_Renderer *renderer)
{
    PS3_RenderData *data = (PS3_RenderData *)renderer->driverdata;
    const int screen_w = data->backbuffer->w;
    const int screen_h = data->backbuffer->h;
    int w = screen_w, h = screen_h;

    if (renderer->window) {
        SDL_GetWindowSizeInPixels(renderer->window, &w, &h);
    }
    data->output.w = SDL_clamp(w, 1, screen_w);
    data->output.h = SDL_clamp(h, 1, screen_h);
    data->output.x = (screen_w - data->output.w) / 2;
    data->output.y = (screen_h - data->output.h) / 2;
}

static void PS3_WindowEvent(SDL_Renderer *renderer, const SDL_WindowEvent *event)
{
    if (event->event == SDL_WINDOWEVENT_SIZE_CHANGED) {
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

static SDL_bool PS3_SupportsBlendMode(SDL_Renderer *renderer, SDL_BlendMode blendMode)
{
    /* Blending is done by the CPU, which supports all the standard modes */
    switch (blendMode) {
    case SDL_BLENDMODE_NONE:
    case SDL_BLENDMODE_BLEND:
    case SDL_BLENDMODE_ADD:
    case SDL_BLENDMODE_MOD:
    case SDL_BLENDMODE_MUL:
        return SDL_TRUE;
    default:
        return SDL_FALSE;
    }
}

static int PS3_CreateTexture(SDL_Renderer *renderer, SDL_Texture *texture)
{
    PS3_RenderData *data = (PS3_RenderData *)renderer->driverdata;
    PS3_TextureData *texdata;
    void *pixels;
    int bpp, pitch;
    Uint32 Rmask, Gmask, Bmask, Amask;

    if (!SDL_PixelFormatEnumToMasks(texture->format, &bpp, &Rmask, &Gmask, &Bmask, &Amask)) {
        return SDL_SetError("Unknown texture format");
    }

    texdata = (PS3_TextureData *)SDL_calloc(1, sizeof(*texdata));
    if (!texdata) {
        return SDL_OutOfMemory();
    }

    /* The RSX wants 64 byte aligned pitches and offsets */
    pitch = (texture->w * SDL_BYTESPERPIXEL(texture->format) + 63) & ~63;
    pixels = PS3_AllocIOMemory(data, (Uint32)texture->h * pitch);
    if (!pixels) {
        SDL_free(texdata);
        return SDL_SetError("Out of memory for a %dx%d texture", texture->w, texture->h);
    }
    SDL_memset(pixels, 0, (size_t)texture->h * pitch);

    if (cellGcmAddressToOffset(pixels, &texdata->offset) != CELL_OK) {
        PS3_FreeIOMemory(data, pixels);
        SDL_free(texdata);
        return SDL_SetError("cellGcmAddressToOffset() failed");
    }

    texdata->surface = SDL_CreateRGBSurfaceFrom(pixels, texture->w, texture->h, bpp, pitch,
                                                Rmask, Gmask, Bmask, Amask);
    if (!texdata->surface) {
        PS3_FreeIOMemory(data, pixels);
        SDL_free(texdata);
        return -1;
    }

    texture->driverdata = texdata;
    return 0;
}

static int PS3_UpdateTexture(SDL_Renderer *renderer, SDL_Texture *texture,
                             const SDL_Rect *rect, const void *pixels, int pitch)
{
    PS3_RenderData *data = (PS3_RenderData *)renderer->driverdata;
    SDL_Surface *surface = ((PS3_TextureData *)texture->driverdata)->surface;
    const Uint8 *src = (const Uint8 *)pixels;
    Uint8 *dst;
    size_t length;
    int row;

    /* The RSX may still be reading this texture */
    PS3_SyncGPU(data);

    dst = (Uint8 *)surface->pixels + rect->y * surface->pitch + rect->x * surface->format->BytesPerPixel;
    length = (size_t)rect->w * surface->format->BytesPerPixel;
    for (row = 0; row < rect->h; ++row) {
        SDL_memcpy(dst, src, length);
        src += pitch;
        dst += surface->pitch;
    }
    return 0;
}

static int PS3_LockTexture(SDL_Renderer *renderer, SDL_Texture *texture,
                           const SDL_Rect *rect, void **pixels, int *pitch)
{
    PS3_RenderData *data = (PS3_RenderData *)renderer->driverdata;
    SDL_Surface *surface = ((PS3_TextureData *)texture->driverdata)->surface;

    PS3_SyncGPU(data);

    *pixels = (void *)((Uint8 *)surface->pixels + rect->y * surface->pitch +
                       rect->x * surface->format->BytesPerPixel);
    *pitch = surface->pitch;
    return 0;
}

static void PS3_UnlockTexture(SDL_Renderer *renderer, SDL_Texture *texture)
{
}

static void PS3_SetTextureScaleMode(SDL_Renderer *renderer, SDL_Texture *texture, SDL_ScaleMode scaleMode)
{
    /* texture->scaleMode is used directly when copying */
}

static int PS3_SetRenderTarget(SDL_Renderer *renderer, SDL_Texture *texture)
{
    PS3_RenderData *data = (PS3_RenderData *)renderer->driverdata;

    PS3_SyncGPU(data);
    if (texture) {
        PS3_TextureData *texdata = (PS3_TextureData *)texture->driverdata;
        data->target = texdata->surface;
        data->target_offset = texdata->offset;
    } else {
        data->target = NULL;
    }
    return 0;
}

static int PS3_QueueNoOp(SDL_Renderer *renderer, SDL_RenderCommand *cmd)
{
    return 0; /* viewport and draw color are read from the commands */
}

static int PS3_QueueDrawPoints(SDL_Renderer *renderer, SDL_RenderCommand *cmd, const SDL_FPoint *points, int count)
{
    SDL_Point *verts = (SDL_Point *)SDL_AllocateRenderVertices(renderer, count * sizeof(SDL_Point), 0, &cmd->data.draw.first);
    int i;

    if (!verts) {
        return -1;
    }
    cmd->data.draw.count = count;
    for (i = 0; i < count; ++i) {
        verts[i].x = (int)points[i].x;
        verts[i].y = (int)points[i].y;
    }
    return 0;
}

static int PS3_QueueFillRects(SDL_Renderer *renderer, SDL_RenderCommand *cmd, const SDL_FRect *rects, int count)
{
    SDL_Rect *verts = (SDL_Rect *)SDL_AllocateRenderVertices(renderer, count * sizeof(SDL_Rect), 0, &cmd->data.draw.first);
    int i;

    if (!verts) {
        return -1;
    }
    cmd->data.draw.count = count;
    for (i = 0; i < count; ++i) {
        verts[i].x = (int)rects[i].x;
        verts[i].y = (int)rects[i].y;
        verts[i].w = SDL_max((int)rects[i].w, 1);
        verts[i].h = SDL_max((int)rects[i].h, 1);
    }
    return 0;
}

static int PS3_QueueCopy(SDL_Renderer *renderer, SDL_RenderCommand *cmd, SDL_Texture *texture,
                         const SDL_Rect *srcrect, const SDL_FRect *dstrect)
{
    SDL_Rect *verts = (SDL_Rect *)SDL_AllocateRenderVertices(renderer, 2 * sizeof(SDL_Rect), 0, &cmd->data.draw.first);

    if (!verts) {
        return -1;
    }
    cmd->data.draw.count = 1;
    SDL_copyp(&verts[0], srcrect);
    verts[1].x = (int)dstrect->x;
    verts[1].y = (int)dstrect->y;
    verts[1].w = (int)dstrect->w;
    verts[1].h = (int)dstrect->h;
    return 0;
}

static int PS3_QueueGeometry(SDL_Renderer *renderer, SDL_RenderCommand *cmd, SDL_Texture *texture,
                             const float *xy, int xy_stride, const SDL_Color *color, int color_stride, const float *uv, int uv_stride,
                             int num_vertices, const void *indices, int num_indices, int size_indices,
                             float scale_x, float scale_y)
{
    const int count = indices ? num_indices : num_vertices;
    const size_t sz = texture ? sizeof(GeometryCopyData) : sizeof(GeometryFillData);
    Uint8 *verts;
    int i;

    verts = (Uint8 *)SDL_AllocateRenderVertices(renderer, count * sz, 0, &cmd->data.draw.first);
    if (!verts) {
        return -1;
    }
    cmd->data.draw.count = count;
    size_indices = indices ? size_indices : 0;

    for (i = 0; i < count; ++i) {
        const float *xy_;
        SDL_Color col_;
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
        col_ = *(const SDL_Color *)((const char *)color + j * color_stride);

        if (texture) {
            GeometryCopyData *ptr = (GeometryCopyData *)verts + i;
            const float *uv_ = (const float *)((const char *)uv + j * uv_stride);
            ptr->src.x = (int)(uv_[0] * texture->w);
            ptr->src.y = (int)(uv_[1] * texture->h);
            ptr->dst.x = (int)(xy_[0] * scale_x);
            ptr->dst.y = (int)(xy_[1] * scale_y);
            trianglepoint_2_fixedpoint(&ptr->dst);
            ptr->color = col_;
        } else {
            GeometryFillData *ptr = (GeometryFillData *)verts + i;
            ptr->dst.x = (int)(xy_[0] * scale_x);
            ptr->dst.y = (int)(xy_[1] * scale_y);
            trianglepoint_2_fixedpoint(&ptr->dst);
            ptr->color = col_;
        }
    }
    return 0;
}

static void PS3_PrepTextureForCopy(const SDL_RenderCommand *cmd)
{
    SDL_Surface *surface = ((PS3_TextureData *)cmd->data.draw.texture->driverdata)->surface;

    SDL_SetSurfaceColorMod(surface, cmd->data.draw.r, cmd->data.draw.g, cmd->data.draw.b);
    SDL_SetSurfaceAlphaMod(surface, cmd->data.draw.a);
    SDL_SetSurfaceBlendMode(surface, cmd->data.draw.blend);
}

/* Returns the viewport in surface coordinates */
static void PS3_GetViewport(PS3_RenderData *data, const PS3_DrawStateCache *drawstate, SDL_Rect *viewport)
{
    if (drawstate->viewport) {
        *viewport = *drawstate->viewport;
    } else {
        viewport->x = viewport->y = 0;
        viewport->w = data->output.w;
        viewport->h = data->output.h;
    }
    if (!data->target) {
        viewport->x += data->output.x;
        viewport->y += data->output.y;
    }
}

static void PS3_SetDrawState(PS3_RenderData *data, SDL_Surface *surface, PS3_DrawStateCache *drawstate)
{
    if (drawstate->surface_cliprect_dirty) {
        SDL_Rect viewport, clip_rect;

        PS3_GetViewport(data, drawstate, &viewport);
        clip_rect = viewport;
        if (drawstate->cliprect) {
            SDL_Rect r;
            r.x = drawstate->cliprect->x + viewport.x;
            r.y = drawstate->cliprect->y + viewport.y;
            r.w = drawstate->cliprect->w;
            r.h = drawstate->cliprect->h;
            if (!SDL_IntersectRect(&clip_rect, &r, &clip_rect)) {
                clip_rect.w = clip_rect.h = 0;
            }
        }
        if (!data->target && !SDL_IntersectRect(&clip_rect, &data->output, &clip_rect)) {
            clip_rect.w = clip_rect.h = 0;
        }
        SDL_SetClipRect(surface, &clip_rect);
        drawstate->surface_cliprect_dirty = SDL_FALSE;
    }
}

static void PS3_OffsetPoints(SDL_Point *points, int count, int x, int y)
{
    int i;
    for (i = 0; i < count; ++i) {
        points[i].x += x;
        points[i].y += y;
    }
}

/* Copy a texture to the back buffer or the target with the RSX, if it can do it */
static SDL_bool PS3_CopyWithRSX(PS3_RenderData *data, SDL_Surface *surface, const SDL_RenderCommand *cmd,
                                const SDL_Rect *srcrect, const SDL_Rect *dstrect)
{
    const PS3_TextureData *texdata = (const PS3_TextureData *)cmd->data.draw.texture->driverdata;
    const SDL_Surface *src = texdata->surface;
    CellGcmTransferScale scale;
    CellGcmTransferSurface dst;
    SDL_Rect clip;

    /* The RSX transfer can only copy (and scale) opaque 32-bit RGB pixels */
    if (cmd->data.draw.blend != SDL_BLENDMODE_NONE ||
        (cmd->data.draw.r & cmd->data.draw.g & cmd->data.draw.b & cmd->data.draw.a) != 0xFF ||
        (src->format->format != SDL_PIXELFORMAT_ARGB8888 && src->format->format != SDL_PIXELFORMAT_RGB888) ||
        src->w < 2 || src->w > PS3_TRANSFER_MAX_W || (src->w & 1) || src->h > PS3_TRANSFER_MAX_H ||
        srcrect->w <= 0 || srcrect->h <= 0 || dstrect->w <= 0 || dstrect->h <= 0 ||
        dstrect->w > PS3_TRANSFER_MAX_H || dstrect->h > PS3_TRANSFER_MAX_H) {
        return SDL_FALSE;
    }

    if (!SDL_IntersectRect(dstrect, &surface->clip_rect, &clip)) {
        return SDL_TRUE; /* nothing to draw */
    }

    SDL_zero(scale);
    scale.conversion = CELL_GCM_TRANSFER_CONVERSION_TRUNCATE;
    scale.format = (src->format->format == SDL_PIXELFORMAT_RGB888) ? CELL_GCM_TRANSFER_SCALE_FORMAT_X8R8G8B8 : CELL_GCM_TRANSFER_SCALE_FORMAT_A8R8G8B8;
    scale.operation = CELL_GCM_TRANSFER_OPERATION_SRCCOPY;
    scale.clipX = clip.x;
    scale.clipY = clip.y;
    scale.clipW = clip.w;
    scale.clipH = clip.h;
    scale.outX = dstrect->x;
    scale.outY = dstrect->y;
    scale.outW = dstrect->w;
    scale.outH = dstrect->h;
    scale.ratioX = (srcrect->w << 20) / dstrect->w; /* 12.20 fixed point */
    scale.ratioY = (srcrect->h << 20) / dstrect->h;
    scale.inW = src->w;
    scale.inH = src->h;
    scale.pitch = src->pitch;
    scale.offset = texdata->offset;
    scale.inX = (Uint16)(srcrect->x << 4); /* 12.4 fixed point */
    scale.inY = (Uint16)(srcrect->y << 4);
    scale.origin = CELL_GCM_TRANSFER_ORIGIN_CORNER;
    scale.interp = (cmd->data.draw.texture->scaleMode == SDL_ScaleModeNearest) ? CELL_GCM_TRANSFER_INTERPOLATOR_ZOH : CELL_GCM_TRANSFER_INTERPOLATOR_FOH;

    SDL_zero(dst);
    dst.format = CELL_GCM_TRANSFER_SURFACE_FORMAT_A8R8G8B8;
    dst.pitch = surface->pitch;
    dst.offset = data->target ? data->target_offset : data->backbuffer_offset;

    cellGcmSetTransferScaleMode(data->context, CELL_GCM_TRANSFER_MAIN_TO_MAIN, CELL_GCM_TRANSFER_SURFACE);
    cellGcmSetTransferScaleSurface(data->context, &scale, &dst);
    data->gpu_pending = SDL_TRUE;
    data->only_fence_pending = SDL_FALSE;
    return SDL_TRUE;
}

static void PS3_CopyWithCPU(SDL_Surface *surface, const SDL_RenderCommand *cmd, const SDL_Rect *srcrect, SDL_Rect *dstrect)
{
    SDL_Texture *texture = cmd->data.draw.texture;
    SDL_Surface *src = ((PS3_TextureData *)texture->driverdata)->surface;

    PS3_PrepTextureForCopy(cmd);

    if (srcrect->w == dstrect->w && srcrect->h == dstrect->h) {
        SDL_BlitSurface(src, srcrect, surface, dstrect);
    } else if (dstrect->x < 0 || dstrect->y < 0 || dstrect->x + dstrect->w > surface->w || dstrect->y + dstrect->h > surface->h) {
        /* Scale to an intermediate surface so clipping doesn't change the proportions */
        SDL_Surface *tmp = SDL_CreateRGBSurfaceWithFormat(0, dstrect->w, dstrect->h, 0, src->format->format);
        if (tmp) {
            SDL_Rect r;
            r.x = 0;
            r.y = 0;
            r.w = dstrect->w;
            r.h = dstrect->h;
            SDL_SetSurfaceBlendMode(src, SDL_BLENDMODE_NONE);
            SDL_SetSurfaceColorMod(src, 255, 255, 255);
            SDL_SetSurfaceAlphaMod(src, 255);
            SDL_PrivateUpperBlitScaled(src, srcrect, tmp, &r, texture->scaleMode);
            SDL_SetSurfaceColorMod(tmp, cmd->data.draw.r, cmd->data.draw.g, cmd->data.draw.b);
            SDL_SetSurfaceAlphaMod(tmp, cmd->data.draw.a);
            SDL_SetSurfaceBlendMode(tmp, cmd->data.draw.blend);
            SDL_BlitSurface(tmp, NULL, surface, dstrect);
            SDL_FreeSurface(tmp);
        }
    } else {
        SDL_PrivateUpperBlitScaled(src, srcrect, surface, dstrect, texture->scaleMode);
    }
}

static int PS3_RunCommandQueue(SDL_Renderer *renderer, SDL_RenderCommand *cmd, void *vertices, size_t vertsize)
{
    PS3_RenderData *data = (PS3_RenderData *)renderer->driverdata;
    SDL_Surface *surface = PS3_ActivateRenderer(renderer);
    PS3_DrawStateCache drawstate;
    SDL_Rect viewport;

    if (!surface) {
        return -1;
    }

    drawstate.viewport = NULL;
    drawstate.cliprect = NULL;
    drawstate.surface_cliprect_dirty = SDL_TRUE;

    while (cmd) {
        switch (cmd->command) {
        case SDL_RENDERCMD_SETDRAWCOLOR:
            break; /* the color is in the draw commands */

        case SDL_RENDERCMD_SETVIEWPORT:
            drawstate.viewport = &cmd->data.viewport.rect;
            drawstate.surface_cliprect_dirty = SDL_TRUE;
            break;

        case SDL_RENDERCMD_SETCLIPRECT:
            drawstate.cliprect = cmd->data.cliprect.enabled ? &cmd->data.cliprect.rect : NULL;
            drawstate.surface_cliprect_dirty = SDL_TRUE;
            break;

        case SDL_RENDERCMD_CLEAR:
        {
            const Uint32 color = SDL_MapRGBA(surface->format, cmd->data.color.r, cmd->data.color.g,
                                             cmd->data.color.b, cmd->data.color.a);
            PS3_SyncGPU(data);
            /* By definition the clear ignores the clip rect, but not the window area */
            SDL_SetClipRect(surface, data->target ? NULL : &data->output);
            SDL_FillRect(surface, NULL, color);
            drawstate.surface_cliprect_dirty = SDL_TRUE;
            break;
        }

        case SDL_RENDERCMD_DRAW_POINTS:
        case SDL_RENDERCMD_DRAW_LINES:
        {
            const Uint8 r = cmd->data.draw.r, g = cmd->data.draw.g, b = cmd->data.draw.b, a = cmd->data.draw.a;
            const int count = (int)cmd->data.draw.count;
            SDL_Point *verts = (SDL_Point *)((Uint8 *)vertices + cmd->data.draw.first);
            const SDL_BlendMode blend = cmd->data.draw.blend;

            PS3_SyncGPU(data);
            PS3_SetDrawState(data, surface, &drawstate);
            PS3_GetViewport(data, &drawstate, &viewport);
            PS3_OffsetPoints(verts, count, viewport.x, viewport.y);

            if (cmd->command == SDL_RENDERCMD_DRAW_POINTS) {
                if (blend == SDL_BLENDMODE_NONE) {
                    SDL_DrawPoints(surface, verts, count, SDL_MapRGBA(surface->format, r, g, b, a));
                } else {
                    SDL_BlendPoints(surface, verts, count, blend, r, g, b, a);
                }
            } else {
                if (blend == SDL_BLENDMODE_NONE) {
                    SDL_DrawLines(surface, verts, count, SDL_MapRGBA(surface->format, r, g, b, a));
                } else {
                    SDL_BlendLines(surface, verts, count, blend, r, g, b, a);
                }
            }
            break;
        }

        case SDL_RENDERCMD_FILL_RECTS:
        {
            const Uint8 r = cmd->data.draw.r, g = cmd->data.draw.g, b = cmd->data.draw.b, a = cmd->data.draw.a;
            const int count = (int)cmd->data.draw.count;
            SDL_Rect *verts = (SDL_Rect *)((Uint8 *)vertices + cmd->data.draw.first);
            const SDL_BlendMode blend = cmd->data.draw.blend;
            int i;

            PS3_SyncGPU(data);
            PS3_SetDrawState(data, surface, &drawstate);
            PS3_GetViewport(data, &drawstate, &viewport);
            for (i = 0; i < count; ++i) {
                verts[i].x += viewport.x;
                verts[i].y += viewport.y;
            }

            if (blend == SDL_BLENDMODE_NONE) {
                SDL_FillRects(surface, verts, count, SDL_MapRGBA(surface->format, r, g, b, a));
            } else {
                SDL_BlendFillRects(surface, verts, count, blend, r, g, b, a);
            }
            break;
        }

        case SDL_RENDERCMD_COPY:
        {
            SDL_Rect *verts = (SDL_Rect *)((Uint8 *)vertices + cmd->data.draw.first);
            const SDL_Rect *srcrect = &verts[0];
            SDL_Rect *dstrect = &verts[1];

            PS3_SetDrawState(data, surface, &drawstate);
            PS3_GetViewport(data, &drawstate, &viewport);
            dstrect->x += viewport.x;
            dstrect->y += viewport.y;

            if (!PS3_CopyWithRSX(data, surface, cmd, srcrect, dstrect)) {
                PS3_SyncGPU(data);
                PS3_CopyWithCPU(surface, cmd, srcrect, dstrect);
            }
            break;
        }

        case SDL_RENDERCMD_COPY_EX:
            break; /* rotated copies are done with geometry */

        case SDL_RENDERCMD_GEOMETRY:
        {
            const int count = (int)cmd->data.draw.count;
            SDL_Texture *texture = cmd->data.draw.texture;
            SDL_Point vp;
            int i;

            PS3_SyncGPU(data);
            PS3_SetDrawState(data, surface, &drawstate);
            PS3_GetViewport(data, &drawstate, &viewport);
            vp.x = viewport.x;
            vp.y = viewport.y;
            trianglepoint_2_fixedpoint(&vp);

            if (texture) {
                GeometryCopyData *ptr = (GeometryCopyData *)((Uint8 *)vertices + cmd->data.draw.first);
                SDL_Surface *src = ((PS3_TextureData *)texture->driverdata)->surface;

                PS3_PrepTextureForCopy(cmd);
                for (i = 0; i < count; ++i) {
                    ptr[i].dst.x += vp.x;
                    ptr[i].dst.y += vp.y;
                }
                for (i = 0; i + 2 < count; i += 3, ptr += 3) {
                    SDL_SW_BlitTriangle(src, &ptr[0].src, &ptr[1].src, &ptr[2].src,
                                        surface, &ptr[0].dst, &ptr[1].dst, &ptr[2].dst,
                                        ptr[0].color, ptr[1].color, ptr[2].color);
                }
            } else {
                GeometryFillData *ptr = (GeometryFillData *)((Uint8 *)vertices + cmd->data.draw.first);

                for (i = 0; i < count; ++i) {
                    ptr[i].dst.x += vp.x;
                    ptr[i].dst.y += vp.y;
                }
                for (i = 0; i + 2 < count; i += 3, ptr += 3) {
                    SDL_SW_FillTriangle(surface, &ptr[0].dst, &ptr[1].dst, &ptr[2].dst,
                                        cmd->data.draw.blend, ptr[0].color, ptr[1].color, ptr[2].color);
                }
            }
            break;
        }

        case SDL_RENDERCMD_NO_OP:
            break;
        }

        cmd = cmd->next;
    }

    return 0;
}

static int PS3_RenderReadPixels(SDL_Renderer *renderer, const SDL_Rect *rect,
                                Uint32 format, void *pixels, int pitch)
{
    PS3_RenderData *data = (PS3_RenderData *)renderer->driverdata;
    SDL_Surface *surface = PS3_ActivateRenderer(renderer);
    SDL_Rect final_rect = *rect;
    void *src_pixels;

    if (!surface) {
        return -1;
    }

    PS3_SyncGPU(data);

    /* The rect is already adjusted for the viewport, but not for the window position */
    if (!data->target) {
        final_rect.x += data->output.x;
        final_rect.y += data->output.y;
    }
    if (final_rect.x < 0 || final_rect.x + final_rect.w > surface->w ||
        final_rect.y < 0 || final_rect.y + final_rect.h > surface->h) {
        return SDL_SetError("Tried to read outside of surface bounds");
    }

    src_pixels = (void *)((Uint8 *)surface->pixels + final_rect.y * surface->pitch +
                          final_rect.x * surface->format->BytesPerPixel);
    return SDL_ConvertPixels(final_rect.w, final_rect.h, surface->format->format, src_pixels,
                             surface->pitch, format, pixels, pitch);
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
    PS3_PendingFree *entry;

    /* Free what the RSX was done with by the last present, without waiting */
    if (PS3_FenceReached(data)) {
        PS3_FreePendingMemory(data, SDL_FALSE);
    }

    /* Copy the frame to the display buffer, after any transfers into it */
    cellGcmSetTransferImage(data->context, CELL_GCM_TRANSFER_MAIN_TO_LOCAL,
                            data->screen_offsets[data->current_screen], data->screen_pitch, 0, 0,
                            data->backbuffer_offset, data->backbuffer->pitch, 0, 0,
                            data->backbuffer->w, data->backbuffer->h, data->backbuffer->format->BytesPerPixel);

    /* Once the RSX passes this, it's done with the back buffer and the textures */
    cellGcmSetReferenceCommand(data->context, ++data->finish_ref);
    data->last_fence = data->finish_ref;
    data->gpu_pending = SDL_TRUE;
    data->only_fence_pending = SDL_TRUE;
    for (entry = data->pending_free; entry; entry = entry->next) {
        entry->fenced = SDL_TRUE;
    }
    rsxFlushBuffer(data->context);

    /* Stay at most a frame ahead of the display */
    if (data->first_flip) {
        cellGcmResetFlipStatus();
        data->first_flip = SDL_FALSE;
    } else {
        PS3_WaitFlip();
    }

    /* The RSX doesn't touch the other display buffer until this flip happened */
    cellGcmSetFlip(data->context, data->current_screen);
    cellGcmSetWaitFlip(data->context);
    rsxFlushBuffer(data->context);

    data->current_screen = (data->current_screen + 1) % PS3_NUM_SCREENS;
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

static void PS3_DestroyTexture(SDL_Renderer *renderer, SDL_Texture *texture)
{
    PS3_RenderData *data = (PS3_RenderData *)renderer->driverdata;
    PS3_TextureData *texdata = (PS3_TextureData *)texture->driverdata;

    if (!texdata) {
        return;
    }

    if (data->target == texdata->surface) {
        data->target = NULL;
    }
    /* The RSX may still be reading the texture */
    PS3_FreeIOMemoryLater(data, texdata->surface->pixels);
    SDL_FreeSurface(texdata->surface);
    SDL_free(texdata);
    texture->driverdata = NULL;
}

static void PS3_DestroyRenderer(SDL_Renderer *renderer)
{
    PS3_RenderData *data = (PS3_RenderData *)renderer->driverdata;
    int i;

    if (data) {
        /* Wait for the flips too, before freeing the display buffers */
        rsxFinish(data->context, ++data->finish_ref);
        data->gpu_pending = SDL_FALSE;
        PS3_FreePendingMemory(data, SDL_TRUE);
        if (data->backbuffer) {
            void *pixels = data->backbuffer->pixels;
            SDL_FreeSurface(data->backbuffer);
            PS3_FreeIOMemory(data, pixels);
        }
        PS3_DestroyPools(data);
        for (i = 0; i < PS3_NUM_SCREENS; ++i) {
            if (data->screen_pixels[i]) {
                rsxFree(data->screen_pixels[i]);
            }
        }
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
    int i, bpp, pitch;
    Uint32 Rmask, Gmask, Bmask, Amask;

    if (!display || !device || SDL_strcmp(device->name, "ps3") != 0) {
        return SDL_SetError("The PS3 renderer needs the PS3 video driver");
    }
    mode = &display->current_mode;
    if (!SDL_PixelFormatEnumToMasks(mode->format, &bpp, &Rmask, &Gmask, &Bmask, &Amask)) {
        return SDL_SetError("Unknown display format");
    }

    data = (PS3_RenderData *)SDL_calloc(1, sizeof(*data));
    if (!data) {
        return SDL_OutOfMemory();
    }
    renderer->driverdata = data;

    data->context = ((SDL_DeviceData *)device->driverdata)->gcm_context;
    data->current_screen = 0;
    data->first_flip = SDL_TRUE;

    /* The display buffers are in RSX local memory; the pitch must be a multiple of 64 */
    pitch = (mode->w * SDL_BYTESPERPIXEL(mode->format) + 63) & ~63;
    data->screen_pitch = (Uint32)pitch;
    for (i = 0; i < PS3_NUM_SCREENS; ++i) {
        data->screen_pixels[i] = rsxMemalign(64, (Uint32)mode->h * pitch);
        if (!data->screen_pixels[i]) {
            PS3_DestroyRenderer(renderer);
            return SDL_SetError("Out of RSX memory for the screen buffers");
        }
        SDL_memset(data->screen_pixels[i], 0, (size_t)mode->h * pitch);

        if (cellGcmAddressToOffset(data->screen_pixels[i], &data->screen_offsets[i]) != CELL_OK ||
            cellGcmSetDisplayBuffer(i, data->screen_offsets[i], pitch, mode->w, mode->h) != CELL_OK) {
            PS3_DestroyRenderer(renderer);
            return SDL_SetError("Couldn't set up the display buffers");
        }
    }

    /* The back buffer is in main memory, where the CPU can read it quickly */
    {
        void *pixels = PS3_AllocIOMemory(data, (Uint32)mode->h * pitch);
        if (!pixels) {
            PS3_DestroyRenderer(renderer);
            return SDL_SetError("Out of memory for the back buffer");
        }
        SDL_memset(pixels, 0, (size_t)mode->h * pitch);

        data->backbuffer = SDL_CreateRGBSurfaceFrom(pixels, mode->w, mode->h, bpp, pitch, Rmask, Gmask, Bmask, Amask);
        if (!data->backbuffer) {
            PS3_FreeIOMemory(data, pixels);
            PS3_DestroyRenderer(renderer);
            return -1;
        }
        if (cellGcmAddressToOffset(pixels, &data->backbuffer_offset) != CELL_OK) {
            PS3_DestroyRenderer(renderer);
            return SDL_SetError("cellGcmAddressToOffset() failed");
        }
    }

    renderer->WindowEvent = PS3_WindowEvent;
    renderer->GetOutputSize = PS3_GetOutputSize;
    renderer->SupportsBlendMode = PS3_SupportsBlendMode;
    renderer->CreateTexture = PS3_CreateTexture;
    renderer->UpdateTexture = PS3_UpdateTexture;
    renderer->LockTexture = PS3_LockTexture;
    renderer->UnlockTexture = PS3_UnlockTexture;
    renderer->SetTextureScaleMode = PS3_SetTextureScaleMode;
    renderer->SetRenderTarget = PS3_SetRenderTarget;
    renderer->QueueSetViewport = PS3_QueueNoOp;
    renderer->QueueSetDrawColor = PS3_QueueNoOp;
    renderer->QueueDrawPoints = PS3_QueueDrawPoints;
    renderer->QueueDrawLines = PS3_QueueDrawPoints; /* lines and points queue the same way */
    renderer->QueueFillRects = PS3_QueueFillRects;
    renderer->QueueCopy = PS3_QueueCopy;
    renderer->QueueCopyEx = NULL; /* rotated copies go through QueueGeometry */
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
        2,
        { SDL_PIXELFORMAT_ARGB8888, SDL_PIXELFORMAT_RGB888 },
        PS3_TRANSFER_MAX_W,
        PS3_TRANSFER_MAX_H
    }
};

#endif /* SDL_VIDEO_RENDER_PS3 */

/* vi: set ts=4 sw=4 expandtab: */
