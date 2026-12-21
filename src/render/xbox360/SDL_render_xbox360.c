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

#if SDL_VIDEO_RENDER_XBOX360

/* Xbox 360 render driver.

   This follows the structure of the Direct3D 9 renderer, with the
   differences the Xbox 360 GPU requires:

   - There is no fixed function pipeline, everything is drawn with the
     shaders in shaders/SDL_xbox360_shaders.hlsl.
   - The GPU reads the common 32 and 16 bit formats directly: each format's
     swizzle puts the channels in order (see XBOX360_TextureFormats). YUV
     textures are converted by the pixel shaders, with the conversion's
     constants; planar and NV formats are a texture for each plane, and
     the packed ones (YUY2, UYVY) one texture whose format gives each pixel
     its Y and its pair's U and V.
     Render targets are always ARGB8888 or RGB888, and updates of targets
     in other formats are converted.
   - Textures live in unified memory and are linear (D3DFMT_LIN_*), so they
     are written in place after waiting for the GPU to stop using them.
     Textures get a second copy instead, the first time the whole texture
     is written while the GPU still uses it (as when it's updated every
     frame), and the two take turns. (Textures are write-combined memory, too slow for the CPU to
     read, so partial writes can't copy the rest over, and wait.)
     The exceptions are target textures and the backbuffer copy: Resolve
     always writes tiled data, so those are tiled, and pixels are tiled and
     untiled with XGTileTextureLevel()/XGUntileTextureLevel() when the CPU
     writes or reads them.
   - Rendering happens in EDRAM. Every target texture has an EDRAM surface:
     above the backbuffer's if it fits there, or else at the start of EDRAM,
     over the backbuffer. When the render target changes, what was drawn in
     the old target is resolved into its texture, and the new target's
     texture is drawn back into EDRAM if another target used that part of
     it since (unless the first thing drawn is a clear), so targets (and the
     backbuffer) keep their contents like on other platforms. The backbuffer
     is only resolved when a target at the start of EDRAM is drawn to. The
     target is bound lazily, right before drawing, so presenting always
     happens from the backbuffer.
   - Rectangles and copies are quads (D3DPT_QUADLIST), and consecutive
     draws with the same state are merged into one.
*/

#include "SDL_hints.h"
#include "../SDL_sysrender.h"
#include "../../core/windows/SDL_windows.h"
#include "../../core/xbox360/SDL_xbox360.h"

#include <xgraphics.h>

#include "SDL_shaders_xbox360_compiled.h"

/* Maximum number of vertices per DrawPrimitiveUP call (a multiple of 3 and 4),
   so large batches don't overflow the command ring buffer */
#define XBOX360_MAX_UP_VERTICES 6000

/* EDRAM is 10 MB: 2048 tiles of 80x16 32-bit pixels */
#define XBOX360_EDRAM_TILES  2048

typedef enum
{
    SHADER_SOLID,
    SHADER_TEXTURE,
    SHADER_YUV_PLANAR,
    SHADER_YUV_NV,
    SHADER_YUV_PACKED,
    NUM_SHADERS
} XBOX360_Shader;

typedef struct
{
    float x, y, z;
    DWORD color;
    float u, v;
} Vertex;

typedef struct
{
    SDL_Rect viewport;
    SDL_bool viewport_dirty;
    SDL_bool texture_valid; /* FALSE when the texture state is unknown */
    SDL_Texture *texture;
    SDL_BlendMode blend;
    SDL_bool cliprect_enabled;
    SDL_bool cliprect_enabled_dirty;
    SDL_Rect cliprect;
    SDL_bool cliprect_dirty;
    D3DPixelShader *shader;
    D3DTEXTUREFILTERTYPE scaleMode[3];
} XBOX360_DrawStateCache;

typedef struct
{
    Direct3D *d3d;
    D3DDevice *device;
    D3DPRESENT_PARAMETERS pparams;
    D3DSurface *backbuffer;      /* default render target (EDRAM) */
    D3DTexture *backbuffer_copy; /* backbuffer contents while a target is over them in EDRAM */
    SDL_bool backbuffer_saved;
    SDL_Texture *edram_owner;     /* the target being drawn to, NULL for the backbuffer */
    SDL_bool backbuffer_in_edram; /* the backbuffer's contents are in EDRAM */
    SDL_Texture *edram_upper;     /* the target whose contents are in EDRAM above the backbuffer */
    SDL_Texture *edram_lower;     /* the target whose contents are in EDRAM over the backbuffer */
    DWORD upper_base;             /* the first EDRAM tile above the backbuffer */
    D3DVertexDeclaration *vertex_decl;
    D3DVertexShader *vertex_shader;
    D3DPixelShader *shaders[NUM_SHADERS];
    SDL_bool beginScene;
    DWORD render_thread; /* the thread that presents */
    XBOX360_DrawStateCache drawstate;
} XBOX360_RenderData;

typedef struct
{
    D3DTexture *texture;
    D3DTexture *spare;   /* the texture's other copy, or NULL */
    D3DSurface *surface; /* EDRAM surface, for target textures */
    SDL_bool upper;      /* the surface is above the backbuffer in EDRAM */
    Uint32 storage_format; /* the format the texture is kept in */
    XBOX360_Shader shader; /* the pixel shader that reads it */
    D3DTEXTUREFILTERTYPE scaleMode;
    int w, h;

#if SDL_HAVE_YUV
    /* YUV textures in planes: YV12 and IYUV (Y, U and V) or NV12 and NV21
       (Y and UV). Packed YUY2 and UYVY are one texture. */
    SDL_bool yuv;
    D3DTexture *utexture; /* U, or UV */
    D3DTexture *vtexture;
    D3DTexture *uspare;
    D3DTexture *vspare;
    Uint8 *pixels;
    void *pixels_allocation; /* where pixels is */
    int pitch;
    SDL_Rect locked_rect;
    SDL_bool staged; /* locked through pixels */
#endif
} XBOX360_TextureData;

static const D3DVERTEXELEMENT9 XBOX360_VertexElements[] = {
    { 0, 0, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
    { 0, 12, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR, 0 },
    { 0, 16, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
    D3DDECL_END()
};

static int XBOX360_SetError(const char *prefix, HRESULT result)
{
    return SDL_SetError("%s: error 0x%.8lx", prefix, (unsigned long)result);
}

/* The texture formats the GPU reads directly. A format's endian swap makes
   the GPU see the pixel as the CPU's 32 or 16 bit value, its components
   X, Y, Z and W are that value's channels from the lowest bits up, and the
   swizzle says which of them are red, green, blue and alpha. */
#define XBOX360_SWIZZLE(r, g, b, a) ((r) | (g) << 3 | (b) << 6 | (a) << 9)
#define XBOX360_LINEAR_FORMAT(gpuformat, endian, r, g, b, a)                                \
    (D3DFORMAT)MAKED3DFMT(gpuformat, endian, FALSE, GPUSIGN_ALL_UNSIGNED, GPUNUMFORMAT_FRACTION, \
                          XBOX360_SWIZZLE(GPUSWIZZLE_##r, GPUSWIZZLE_##g, GPUSWIZZLE_##b, GPUSWIZZLE_##a))
#define XBOX360_FORMAT_32(r, g, b, a) XBOX360_LINEAR_FORMAT(GPUTEXTUREFORMAT_8_8_8_8, GPUENDIAN_8IN32, r, g, b, a)
#define XBOX360_FORMAT_16(gpuformat, r, g, b, a) XBOX360_LINEAR_FORMAT(gpuformat, GPUENDIAN_8IN16, r, g, b, a)

static const struct
{
    Uint32 format;
    D3DFORMAT d3dformat;
} XBOX360_TextureFormats[] = {
    { SDL_PIXELFORMAT_ARGB8888, XBOX360_FORMAT_32(Z, Y, X, W) },
    { SDL_PIXELFORMAT_RGB888, XBOX360_FORMAT_32(Z, Y, X, 1) },
    { SDL_PIXELFORMAT_ABGR8888, XBOX360_FORMAT_32(X, Y, Z, W) },
    { SDL_PIXELFORMAT_BGR888, XBOX360_FORMAT_32(X, Y, Z, 1) },
    { SDL_PIXELFORMAT_RGBA8888, XBOX360_FORMAT_32(W, Z, Y, X) },
    { SDL_PIXELFORMAT_BGRA8888, XBOX360_FORMAT_32(Y, Z, W, X) },
    { SDL_PIXELFORMAT_RGB565, XBOX360_FORMAT_16(GPUTEXTUREFORMAT_5_6_5, Z, Y, X, 1) },
    { SDL_PIXELFORMAT_ARGB1555, XBOX360_FORMAT_16(GPUTEXTUREFORMAT_1_5_5_5, Z, Y, X, W) },
    { SDL_PIXELFORMAT_RGB555, XBOX360_FORMAT_16(GPUTEXTUREFORMAT_1_5_5_5, Z, Y, X, 1) },
    { SDL_PIXELFORMAT_ARGB4444, XBOX360_FORMAT_16(GPUTEXTUREFORMAT_4_4_4_4, Z, Y, X, W) },
    /* The first plane of YUV formats: Y, or for packed formats, Y, U and V
       in red, green and blue. The two pixels of a 32 bit word share U and V,
       and the GPU gives each its own Y. */
    { SDL_PIXELFORMAT_YV12, D3DFMT_LIN_L8 },
    { SDL_PIXELFORMAT_IYUV, D3DFMT_LIN_L8 },
    { SDL_PIXELFORMAT_NV12, D3DFMT_LIN_L8 },
    { SDL_PIXELFORMAT_NV21, D3DFMT_LIN_L8 },
    { SDL_PIXELFORMAT_YUY2, XBOX360_LINEAR_FORMAT(GPUTEXTUREFORMAT_Cr_Y1_Cb_Y0_REP, GPUENDIAN_NONE, Y, Z, X, 1) }, /* Y0 U Y1 V */
    { SDL_PIXELFORMAT_UYVY, XBOX360_LINEAR_FORMAT(GPUTEXTUREFORMAT_Y1_Cr_Y0_Cb_REP, GPUENDIAN_NONE, Y, Z, X, 1) }  /* U Y0 V Y1 */
};

/* The format of a YUV texture's second (and third) plane, at half the size:
   U or V, or U and V in red and green */
static D3DFORMAT XBOX360_GetChromaFormat(Uint32 format)
{
    switch (format) {
    case SDL_PIXELFORMAT_NV12:
        return XBOX360_LINEAR_FORMAT(GPUTEXTUREFORMAT_8_8, GPUENDIAN_NONE, X, Y, 0, 1); /* U V */
    case SDL_PIXELFORMAT_NV21:
        return XBOX360_LINEAR_FORMAT(GPUTEXTUREFORMAT_8_8, GPUENDIAN_NONE, Y, X, 0, 1); /* V U */
    default:
        return D3DFMT_LIN_L8;
    }
}

/* What a YUV shader adds to Y, U and V, and the rows that turn them into
   red, green and blue */
static const float *XBOX360_GetYUVConstants(const SDL_Texture *texture)
{
    static const float jpeg[16] = {
        0.0f, -0.501960814f, -0.501960814f, 0.0f,
        1.0000f, 0.0000f, 1.4020f, 0.0f,
        1.0000f, -0.3441f, -0.7141f, 0.0f,
        1.0000f, 1.7720f, 0.0000f, 0.0f
    };
    static const float bt601[16] = {
        -0.0627451017f, -0.501960814f, -0.501960814f, 0.0f,
        1.1644f, 0.0000f, 1.5960f, 0.0f,
        1.1644f, -0.3918f, -0.8130f, 0.0f,
        1.1644f, 2.0172f, 0.0000f, 0.0f
    };
    static const float bt709[16] = {
        -0.0627451017f, -0.501960814f, -0.501960814f, 0.0f,
        1.1644f, 0.0000f, 1.7927f, 0.0f,
        1.1644f, -0.2132f, -0.5329f, 0.0f,
        1.1644f, 2.1124f, 0.0000f, 0.0f
    };

    switch (SDL_GetYUVConversionModeForResolution(texture->w, texture->h)) {
    case SDL_YUV_CONVERSION_JPEG:
        return jpeg;
    case SDL_YUV_CONVERSION_BT601:
        return bt601;
    case SDL_YUV_CONVERSION_BT709:
        return bt709;
    default:
        return NULL;
    }
}

/* Render targets are written by Resolve, so they're always kept as
   ARGB8888 or RGB888, and updates in other formats are converted */
static Uint32 XBOX360_GetStorageFormat(const SDL_Texture *texture)
{
    if (texture->access != SDL_TEXTUREACCESS_TARGET || SDL_ISPIXELFORMAT_FOURCC(texture->format)) {
        return texture->format;
    }
    return SDL_ISPIXELFORMAT_ALPHA(texture->format) ? SDL_PIXELFORMAT_ARGB8888 : SDL_PIXELFORMAT_RGB888;
}

/* Packed YUV textures take pixels in pairs; their width is rounded up */
static SDL_bool XBOX360_IsPackedYUV(Uint32 format)
{
    return (format == SDL_PIXELFORMAT_YUY2 || format == SDL_PIXELFORMAT_UYVY) ? SDL_TRUE : SDL_FALSE;
}

static D3DFORMAT PixelFormatToD3DFMT(Uint32 format, SDL_bool tiled)
{
    size_t i;

    if (tiled) {
        switch (format) {
        case SDL_PIXELFORMAT_ARGB8888:
            return D3DFMT_A8R8G8B8;
        case SDL_PIXELFORMAT_RGB888:
            return D3DFMT_X8R8G8B8;
        default:
            return D3DFMT_UNKNOWN;
        }
    }
    for (i = 0; i < SDL_arraysize(XBOX360_TextureFormats); ++i) {
        if (XBOX360_TextureFormats[i].format == format) {
            return XBOX360_TextureFormats[i].d3dformat;
        }
    }
    return D3DFMT_UNKNOWN;
}

static D3DBLEND GetBlendFunc(SDL_BlendFactor factor)
{
    switch (factor) {
    case SDL_BLENDFACTOR_ZERO:
        return D3DBLEND_ZERO;
    case SDL_BLENDFACTOR_ONE:
        return D3DBLEND_ONE;
    case SDL_BLENDFACTOR_SRC_COLOR:
        return D3DBLEND_SRCCOLOR;
    case SDL_BLENDFACTOR_ONE_MINUS_SRC_COLOR:
        return D3DBLEND_INVSRCCOLOR;
    case SDL_BLENDFACTOR_SRC_ALPHA:
        return D3DBLEND_SRCALPHA;
    case SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA:
        return D3DBLEND_INVSRCALPHA;
    case SDL_BLENDFACTOR_DST_COLOR:
        return D3DBLEND_DESTCOLOR;
    case SDL_BLENDFACTOR_ONE_MINUS_DST_COLOR:
        return D3DBLEND_INVDESTCOLOR;
    case SDL_BLENDFACTOR_DST_ALPHA:
        return D3DBLEND_DESTALPHA;
    case SDL_BLENDFACTOR_ONE_MINUS_DST_ALPHA:
        return D3DBLEND_INVDESTALPHA;
    default:
        break;
    }
    return (D3DBLEND)0;
}

static D3DBLENDOP GetBlendEquation(SDL_BlendOperation operation)
{
    switch (operation) {
    case SDL_BLENDOPERATION_ADD:
        return D3DBLENDOP_ADD;
    case SDL_BLENDOPERATION_SUBTRACT:
        return D3DBLENDOP_SUBTRACT;
    case SDL_BLENDOPERATION_REV_SUBTRACT:
        return D3DBLENDOP_REVSUBTRACT;
    case SDL_BLENDOPERATION_MINIMUM:
        return D3DBLENDOP_MIN;
    case SDL_BLENDOPERATION_MAXIMUM:
        return D3DBLENDOP_MAX;
    default:
        break;
    }
    return (D3DBLENDOP)0;
}

static void XBOX360_InvalidateDrawState(XBOX360_RenderData *data)
{
    data->drawstate.viewport_dirty = SDL_TRUE;
    data->drawstate.cliprect_dirty = SDL_TRUE;
    data->drawstate.cliprect_enabled_dirty = SDL_TRUE;
    data->drawstate.texture_valid = SDL_FALSE;
    data->drawstate.texture = NULL;
    data->drawstate.shader = NULL;
    data->drawstate.blend = SDL_BLENDMODE_INVALID;
    SDL_memset(data->drawstate.scaleMode, 0xFF, sizeof(data->drawstate.scaleMode));
}

static void XBOX360_InitRenderState(XBOX360_RenderData *data)
{
    D3DDevice *device = data->device;
    union { float f; DWORD d; } pointsize;

    IDirect3DDevice9_SetVertexDeclaration(device, data->vertex_decl);
    IDirect3DDevice9_SetVertexShader(device, data->vertex_shader);
    IDirect3DDevice9_SetPixelShader(device, NULL);
    IDirect3DDevice9_SetTexture(device, 0, NULL);
    IDirect3DDevice9_SetTexture(device, 1, NULL);
    IDirect3DDevice9_SetTexture(device, 2, NULL);
    IDirect3DDevice9_SetRenderState(device, D3DRS_ZENABLE, D3DZB_FALSE);
    IDirect3DDevice9_SetRenderState(device, D3DRS_ZWRITEENABLE, FALSE);
    IDirect3DDevice9_SetRenderState(device, D3DRS_CULLMODE, D3DCULL_NONE);
    IDirect3DDevice9_SetRenderState(device, D3DRS_HALFPIXELOFFSET, FALSE);
    IDirect3DDevice9_SetRenderState(device, D3DRS_SEPARATEALPHABLENDENABLE, TRUE);
    pointsize.f = 1.0f;
    IDirect3DDevice9_SetRenderState(device, D3DRS_POINTSIZE, pointsize.d);

    XBOX360_InvalidateDrawState(data);

    /* Start the render with beginScene */
    data->beginScene = SDL_TRUE;
}

static void XBOX360_SetProjection(XBOX360_RenderData *data, int w, int h)
{
    /* Orthographic projection from pixel coordinates; row-major, used as
       mul(position, Projection) in the vertex shader */
    float m[16];

    SDL_zeroa(m);
    m[0] = 2.0f / w;
    m[5] = -2.0f / h;
    m[10] = 1.0f;
    m[12] = -1.0f;
    m[13] = 1.0f;
    m[15] = 1.0f;
    IDirect3DDevice9_SetVertexShaderConstantF(data->device, 0, m, 4);
}

static void XBOX360_SetSampler(XBOX360_RenderData *data, DWORD sampler, D3DTEXTUREFILTERTYPE filter)
{
    if (data->drawstate.scaleMode[sampler] != filter) {
        IDirect3DDevice9_SetSamplerState(data->device, sampler, D3DSAMP_MINFILTER, filter);
        IDirect3DDevice9_SetSamplerState(data->device, sampler, D3DSAMP_MAGFILTER, filter);
        IDirect3DDevice9_SetSamplerState(data->device, sampler, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
        IDirect3DDevice9_SetSamplerState(data->device, sampler, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        IDirect3DDevice9_SetSamplerState(data->device, sampler, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
        data->drawstate.scaleMode[sampler] = filter;
    }
}

static void XBOX360_DrawUP(XBOX360_RenderData *data, D3DPRIMITIVETYPE type, const Vertex *verts, UINT count)
{
    while (count > 0) {
        UINT n = SDL_min(count, XBOX360_MAX_UP_VERTICES);
        UINT primitives;

        switch (type) {
        case D3DPT_TRIANGLELIST:
            primitives = n / 3;
            break;
        case D3DPT_LINESTRIP:
            primitives = n - 1;
            break;
        case D3DPT_QUADLIST:
            primitives = n / 4;
            break;
        default:
            primitives = n;
            break;
        }
        if (primitives == 0) {
            break;
        }
        IDirect3DDevice9_DrawPrimitiveUP(data->device, type, primitives, verts, sizeof(Vertex));

        if (type == D3DPT_LINESTRIP && n < count) {
            /* continue the strip from the last vertex drawn */
            n -= 1;
        }
        verts += n;
        count -= n;
    }
}

/* Draws a texture over the whole render target, without blending. Used to
   restore the contents of a render target into EDRAM. */
static void XBOX360_DrawFullscreenTexture(XBOX360_RenderData *data, D3DTexture *texture, int w, int h)
{
    D3DVIEWPORT9 viewport;
    Vertex verts[6];
    const float l = -0.5f, t = -0.5f, r = (float)w - 0.5f, b = (float)h - 0.5f;
    int i;

    SDL_zeroa(verts);
    verts[0].x = l; verts[0].y = t; verts[0].u = 0.0f; verts[0].v = 0.0f;
    verts[1].x = r; verts[1].y = t; verts[1].u = 1.0f; verts[1].v = 0.0f;
    verts[2].x = l; verts[2].y = b; verts[2].u = 0.0f; verts[2].v = 1.0f;
    verts[3].x = r; verts[3].y = t; verts[3].u = 1.0f; verts[3].v = 0.0f;
    verts[4].x = r; verts[4].y = b; verts[4].u = 1.0f; verts[4].v = 1.0f;
    verts[5].x = l; verts[5].y = b; verts[5].u = 0.0f; verts[5].v = 1.0f;
    for (i = 0; i < SDL_arraysize(verts); ++i) {
        verts[i].color = 0xFFFFFFFF;
    }

    viewport.X = 0;
    viewport.Y = 0;
    viewport.Width = w;
    viewport.Height = h;
    viewport.MinZ = 0.0f;
    viewport.MaxZ = 1.0f;
    IDirect3DDevice9_SetViewport(data->device, &viewport);
    XBOX360_SetProjection(data, w, h);

    IDirect3DDevice9_SetRenderState(data->device, D3DRS_SCISSORTESTENABLE, FALSE);
    IDirect3DDevice9_SetRenderState(data->device, D3DRS_ALPHABLENDENABLE, FALSE);
    IDirect3DDevice9_SetPixelShader(data->device, data->shaders[SHADER_TEXTURE]);
    IDirect3DDevice9_SetTexture(data->device, 0, (D3DBaseTexture *)texture);
    XBOX360_SetSampler(data, 0, D3DTEXF_POINT);

    XBOX360_DrawUP(data, D3DPT_TRIANGLELIST, verts, SDL_arraysize(verts));

    XBOX360_InvalidateDrawState(data);
}

/* Copies what's drawn in EDRAM into the texture of the target being drawn
   to (or the backbuffer copy) */
static void XBOX360_SaveTarget(XBOX360_RenderData *data)
{
    D3DTexture *dest;

    if (data->edram_owner) {
        XBOX360_TextureData *texturedata = (XBOX360_TextureData *)data->edram_owner->driverdata;
        dest = texturedata->texture;
    } else {
        dest = data->backbuffer_copy;
        data->backbuffer_saved = SDL_TRUE;
    }
    IDirect3DDevice9_Resolve(data->device, D3DRESOLVE_RENDERTARGET0 | D3DRESOLVE_ALLFRAGMENTS, NULL,
                             (D3DBaseTexture *)dest, NULL, 0, 0, NULL, 0.0f, 0, NULL);
}

/* Whether a target's contents (NULL for the backbuffer) are in EDRAM */
static SDL_bool XBOX360_InEDRAM(XBOX360_RenderData *data, SDL_Texture *target)
{
    if (!target) {
        return data->backbuffer_in_edram;
    }
    return (target == data->edram_upper || target == data->edram_lower) ? SDL_TRUE : SDL_FALSE;
}

/* EDRAM doesn't hold a target's contents anymore, after the CPU wrote its
   texture or the target was destroyed */
static void XBOX360_ForgetTarget(XBOX360_RenderData *data, SDL_Texture *target)
{
    if (data->edram_upper == target) {
        data->edram_upper = NULL;
    }
    if (data->edram_lower == target) {
        data->edram_lower = NULL;
    }
}

/* Draws to the given target (NULL for the backbuffer), with its contents in
   EDRAM; they aren't restored if the first thing drawn clears it */
static void XBOX360_BindTarget(XBOX360_RenderData *data, SDL_Texture *target, SDL_bool clears)
{
    XBOX360_TextureData *texturedata = target ? (XBOX360_TextureData *)target->driverdata : NULL;

    if (target != data->edram_owner) {
        /* What was drawn in a target is likely to be drawn with next */
        if (data->edram_owner && XBOX360_InEDRAM(data, data->edram_owner)) {
            XBOX360_SaveTarget(data);
        }
        IDirect3DDevice9_SetRenderTarget(data->device, 0, texturedata ? texturedata->surface : data->backbuffer);
        data->edram_owner = target;
        XBOX360_InvalidateDrawState(data);
    }
    if (XBOX360_InEDRAM(data, target)) {
        return;
    }

    if (!target) {
        data->edram_lower = NULL;
        data->backbuffer_in_edram = SDL_TRUE;
        if (data->backbuffer_saved && !clears) {
            XBOX360_DrawFullscreenTexture(data, data->backbuffer_copy, data->pparams.BackBufferWidth, data->pparams.BackBufferHeight);
        }
        return;
    }

    if (texturedata->upper) {
        /* A target over the backbuffer reaches into this part of EDRAM */
        data->edram_lower = NULL;
        data->edram_upper = target;
    } else {
        if (data->backbuffer_in_edram) {
            /* The target goes over the backbuffer */
            IDirect3DDevice9_SetRenderTarget(data->device, 0, data->backbuffer);
            IDirect3DDevice9_Resolve(data->device, D3DRESOLVE_RENDERTARGET0 | D3DRESOLVE_ALLFRAGMENTS, NULL,
                                     (D3DBaseTexture *)data->backbuffer_copy, NULL, 0, 0, NULL, 0.0f, 0, NULL);
            IDirect3DDevice9_SetRenderTarget(data->device, 0, texturedata->surface);
            data->backbuffer_saved = SDL_TRUE;
            data->backbuffer_in_edram = SDL_FALSE;
        }
        /* It doesn't fit above the backbuffer, so it reaches over that
           part of EDRAM too */
        data->edram_upper = NULL;
        data->edram_lower = target;
    }
    if (!clears) {
        XBOX360_DrawFullscreenTexture(data, texturedata->texture, texturedata->w, texturedata->h);
    }
}

static int XBOX360_ActivateRenderer(SDL_Renderer *renderer, SDL_bool clears)
{
    XBOX360_RenderData *data = (XBOX360_RenderData *)renderer->driverdata;

    if (data->beginScene) {
        IDirect3DDevice9_BeginScene(data->device);
        data->beginScene = SDL_FALSE;
    }
    XBOX360_BindTarget(data, renderer->target, clears);
    return 0;
}

/* Whether the first thing a command queue draws is a clear, which covers
   the whole target */
static SDL_bool XBOX360_StartsWithClear(const SDL_RenderCommand *cmd)
{
    for (; cmd; cmd = cmd->next) {
        switch (cmd->command) {
        case SDL_RENDERCMD_NO_OP:
        case SDL_RENDERCMD_SETDRAWCOLOR:
        case SDL_RENDERCMD_SETVIEWPORT:
        case SDL_RENDERCMD_SETCLIPRECT:
            break;
        case SDL_RENDERCMD_CLEAR:
            return SDL_TRUE;
        default:
            return SDL_FALSE;
        }
    }
    return SDL_FALSE;
}

static int XBOX360_GetOutputSize(SDL_Renderer *renderer, int *w, int *h)
{
    SDL_GetWindowSizeInPixels(renderer->window, w, h);
    return 0;
}

static SDL_bool XBOX360_SupportsBlendMode(SDL_Renderer *renderer, SDL_BlendMode blendMode)
{
    SDL_BlendFactor srcColorFactor = SDL_GetBlendModeSrcColorFactor(blendMode);
    SDL_BlendFactor srcAlphaFactor = SDL_GetBlendModeSrcAlphaFactor(blendMode);
    SDL_BlendOperation colorOperation = SDL_GetBlendModeColorOperation(blendMode);
    SDL_BlendFactor dstColorFactor = SDL_GetBlendModeDstColorFactor(blendMode);
    SDL_BlendFactor dstAlphaFactor = SDL_GetBlendModeDstAlphaFactor(blendMode);
    SDL_BlendOperation alphaOperation = SDL_GetBlendModeAlphaOperation(blendMode);

    if (!GetBlendFunc(srcColorFactor) || !GetBlendFunc(srcAlphaFactor) ||
        !GetBlendEquation(colorOperation) ||
        !GetBlendFunc(dstColorFactor) || !GetBlendFunc(dstAlphaFactor) ||
        !GetBlendEquation(alphaOperation)) {
        return SDL_FALSE;
    }
    return SDL_TRUE;
}

/* Unsets the textures from the device. A texture's fence, which says when
   the GPU is done with it, is only set when the texture is unset, so this
   comes before waiting for one (D3DResource_BlockUntilNotBusy() returns
   at once for a texture that's still set). */
static void XBOX360_UnsetTextures(XBOX360_RenderData *data)
{
    if (data->drawstate.texture_valid && !data->drawstate.texture) {
        return; /* none is set */
    }
    IDirect3DDevice9_SetTexture(data->device, 0, NULL);
    IDirect3DDevice9_SetTexture(data->device, 1, NULL);
    IDirect3DDevice9_SetTexture(data->device, 2, NULL);
    data->drawstate.texture_valid = SDL_FALSE;
}

static int XBOX360_CreateTextureRep(D3DDevice *device, D3DTexture **texture, D3DFORMAT format, int w, int h)
{
    HRESULT result;

    if (format == D3DFMT_UNKNOWN) {
        *texture = NULL;
        return SDL_SetError("Unsupported texture format");
    }
    result = IDirect3DDevice9_CreateTexture(device, w, h, 1, 0, format, D3DPOOL_DEFAULT, texture, NULL);
    if (FAILED(result) || !*texture) {
        *texture = NULL;
        return XBOX360_SetError("CreateTexture()", result);
    }
    return 0;
}

/* Before the CPU writes all of a texture's plane: if the GPU
   still uses it, switches to the spare copy, so the write doesn't wait for
   the GPU. The textures must be unset (see XBOX360_UnsetTextures()). */
static void XBOX360_SwapIfBusy(XBOX360_RenderData *data, D3DFORMAT format, D3DTexture **plane, D3DTexture **spare)
{
    D3DTexture *texture = *plane;

    if (!D3DResource_IsBusy((D3DResource *)texture)) {
        return;
    }
    if (!*spare) {
        D3DSURFACE_DESC desc;

        IDirect3DTexture9_GetLevelDesc(texture, 0, &desc);
        if (XBOX360_CreateTextureRep(data->device, spare, format, desc.Width, desc.Height) < 0) {
            SDL_ClearError();
            return; /* out of memory: wait instead */
        }
    }
    *plane = *spare;
    *spare = texture;
}

/* Switches a texture's planes to their spare copies where the GPU still
   uses them, if 'rect' is the whole texture. Not for render targets,
   whose textures are written by the GPU. */
static void XBOX360_PrepareWrite(XBOX360_RenderData *data, SDL_Texture *texture, const SDL_Rect *rect)
{
    XBOX360_TextureData *texturedata = (XBOX360_TextureData *)texture->driverdata;

    XBOX360_UnsetTextures(data);
    if (texture->access == SDL_TEXTUREACCESS_TARGET ||
        rect->x != 0 || rect->y != 0 || rect->w != texture->w || rect->h != texture->h) {
        return;
    }
    XBOX360_SwapIfBusy(data, PixelFormatToD3DFMT(texture->format, SDL_FALSE), &texturedata->texture, &texturedata->spare);
#if SDL_HAVE_YUV
    if (texturedata->utexture) {
        XBOX360_SwapIfBusy(data, XBOX360_GetChromaFormat(texture->format), &texturedata->utexture, &texturedata->uspare);
    }
    if (texturedata->vtexture) {
        XBOX360_SwapIfBusy(data, XBOX360_GetChromaFormat(texture->format), &texturedata->vtexture, &texturedata->vspare);
    }
#endif
}

static DWORD XBOX360_TileFlags(D3DTexture *texture)
{
    return XGIsPackedTexture((D3DBaseTexture *)texture) ? 0 : XGTILE_NONPACKED;
}

static int XBOX360_UpdateTextureRep(D3DTexture *texture, int bpp, int x, int y, int w, int h, const void *pixels, int pitch)
{
    D3DSURFACE_DESC desc;
    RECT d3drect;
    D3DLOCKED_RECT locked;
    const Uint8 *src;
    Uint8 *dst;
    int row, length;

    /* The GPU reads textures straight from memory; don't modify one it's still using */
    D3DResource_BlockUntilNotBusy((D3DResource *)texture);

    IDirect3DTexture9_GetLevelDesc(texture, 0, &desc);
    if (XGIsTiledFormat(desc.Format)) {
        POINT point;
        RECT srcrect;

        point.x = x;
        point.y = y;
        srcrect.left = 0;
        srcrect.top = 0;
        srcrect.right = w;
        srcrect.bottom = h;

        SDL_zero(locked);
        IDirect3DTexture9_LockRect(texture, 0, &locked, NULL, 0);
        if (!locked.pBits) {
            return SDL_SetError("LockRect() failed");
        }
        XGTileTextureLevel(desc.Width, desc.Height, 0, XGGetGpuFormat(desc.Format), XBOX360_TileFlags(texture),
                           locked.pBits, &point, pixels, pitch, &srcrect);
        IDirect3DTexture9_UnlockRect(texture, 0);
        return 0;
    }

    d3drect.left = x;
    d3drect.right = (LONG)x + w;
    d3drect.top = y;
    d3drect.bottom = (LONG)y + h;

    SDL_zero(locked);
    IDirect3DTexture9_LockRect(texture, 0, &locked, &d3drect, 0);
    if (!locked.pBits) {
        return SDL_SetError("LockRect() failed");
    }

    src = (const Uint8 *)pixels;
    dst = (Uint8 *)locked.pBits;
    length = w * bpp;
    if (length == pitch && length == locked.Pitch) {
        SDL_memcpy(dst, src, (size_t)length * h);
    } else {
        if (length > pitch) {
            length = pitch;
        }
        if (length > locked.Pitch) {
            length = locked.Pitch;
        }
        for (row = 0; row < h; ++row) {
            SDL_memcpy(dst, src, length);
            src += pitch;
            dst += locked.Pitch;
        }
    }
    IDirect3DTexture9_UnlockRect(texture, 0);

    return 0;
}

static int XBOX360_CreateTexture(SDL_Renderer *renderer, SDL_Texture *texture)
{
    XBOX360_RenderData *data = (XBOX360_RenderData *)renderer->driverdata;
    XBOX360_TextureData *texturedata;

    texturedata = (XBOX360_TextureData *)SDL_calloc(1, sizeof(*texturedata));
    if (!texturedata) {
        return SDL_OutOfMemory();
    }
    texturedata->scaleMode = (texture->scaleMode == SDL_ScaleModeNearest) ? D3DTEXF_POINT : D3DTEXF_LINEAR;
    texturedata->w = texture->w;
    texturedata->h = texture->h;
    texturedata->storage_format = XBOX360_GetStorageFormat(texture);
    texturedata->shader = SHADER_TEXTURE;

    texture->driverdata = texturedata;

    if (XBOX360_CreateTextureRep(data->device, &texturedata->texture,
                                 PixelFormatToD3DFMT(texturedata->storage_format, texture->access == SDL_TEXTUREACCESS_TARGET),
                                 XBOX360_IsPackedYUV(texture->format) ? (texture->w + 1) & ~1 : texture->w, texture->h) < 0) {
        return -1;
    }

    if (texture->access == SDL_TEXTUREACCESS_TARGET) {
        D3DSURFACE_PARAMETERS params;
        const DWORD tiles = XGSurfaceSize(texture->w, texture->h, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE);
        HRESULT result;

        if (tiles > XBOX360_EDRAM_TILES) {
            return SDL_SetError("Render target %dx%d doesn't fit in EDRAM", texture->w, texture->h);
        }

        /* Targets that fit go above the backbuffer and share that part of
           EDRAM; the others go over the backbuffer (see BindTarget()) */
        SDL_zero(params);
        texturedata->upper = (tiles <= XBOX360_EDRAM_TILES - data->upper_base) ? SDL_TRUE : SDL_FALSE;
        params.Base = texturedata->upper ? data->upper_base : 0;
        params.HierarchicalZBase = 0xFFFFFFFF;
        result = IDirect3DDevice9_CreateRenderTarget(data->device, texture->w, texture->h, D3DFMT_A8R8G8B8,
                                                     D3DMULTISAMPLE_NONE, 0, FALSE, &texturedata->surface, &params);
        if (FAILED(result) || !texturedata->surface) {
            texturedata->surface = NULL;
            return XBOX360_SetError("CreateRenderTarget()", result);
        }
    }

#if SDL_HAVE_YUV
    switch (texture->format) {
    case SDL_PIXELFORMAT_YV12:
    case SDL_PIXELFORMAT_IYUV:
        texturedata->yuv = SDL_TRUE;
        texturedata->shader = SHADER_YUV_PLANAR;
        if (XBOX360_CreateTextureRep(data->device, &texturedata->vtexture, D3DFMT_LIN_L8, (texture->w + 1) / 2, (texture->h + 1) / 2) < 0) {
            return -1;
        }
        SDL_FALLTHROUGH;
    case SDL_PIXELFORMAT_NV12:
    case SDL_PIXELFORMAT_NV21:
        texturedata->yuv = SDL_TRUE;
        if (texturedata->shader == SHADER_TEXTURE) {
            texturedata->shader = SHADER_YUV_NV;
        }
        if (XBOX360_CreateTextureRep(data->device, &texturedata->utexture, XBOX360_GetChromaFormat(texture->format), (texture->w + 1) / 2, (texture->h + 1) / 2) < 0) {
            return -1;
        }
        break;
    case SDL_PIXELFORMAT_YUY2:
    case SDL_PIXELFORMAT_UYVY:
        texturedata->shader = SHADER_YUV_PACKED;
        break;
    default:
        break;
    }
#endif
    return 0;
}

static int XBOX360_UpdateTexture(SDL_Renderer *renderer, SDL_Texture *texture,
                                 const SDL_Rect *rect, const void *pixels, int pitch)
{
    XBOX360_TextureData *texturedata = (XBOX360_TextureData *)texture->driverdata;
    const int bpp = SDL_BYTESPERPIXEL(texture->format);

    if (!texturedata) {
        return SDL_SetError("Texture is not currently available");
    }
    if (texture->access == SDL_TEXTUREACCESS_TARGET) {
        /* Keep what was drawn, and then the texture has the contents */
        XBOX360_RenderData *data = (XBOX360_RenderData *)renderer->driverdata;

        if (data->edram_owner == texture && XBOX360_InEDRAM(data, texture)) {
            XBOX360_SaveTarget(data);
        }
        XBOX360_ForgetTarget(data, texture);
    }
    XBOX360_PrepareWrite((XBOX360_RenderData *)renderer->driverdata, texture, rect);

    if (texturedata->storage_format != texture->format) {
        /* A render target in a format other than the one it's kept in */
        const int converted_pitch = rect->w * SDL_BYTESPERPIXEL(texturedata->storage_format);
        void *converted = SDL_malloc((size_t)converted_pitch * rect->h);
        int status;

        if (!converted) {
            return SDL_OutOfMemory();
        }
        status = SDL_ConvertPixels(rect->w, rect->h, texture->format, pixels, pitch,
                                   texturedata->storage_format, converted, converted_pitch);
        if (status == 0) {
            status = XBOX360_UpdateTextureRep(texturedata->texture, SDL_BYTESPERPIXEL(texturedata->storage_format),
                                              rect->x, rect->y, rect->w, rect->h, converted, converted_pitch);
        }
        SDL_free(converted);
        return status;
    }

    if (XBOX360_IsPackedYUV(texture->format)) {
        /* Pixels come in pairs that share U and V */
        D3DSURFACE_DESC desc;
        int w = (rect->w + 1) & ~1;

        IDirect3DTexture9_GetLevelDesc(texturedata->texture, 0, &desc);
        w = SDL_min(w, (int)desc.Width - rect->x);
        return XBOX360_UpdateTextureRep(texturedata->texture, bpp, rect->x, rect->y, w, rect->h, pixels, pitch);
    }

    if (XBOX360_UpdateTextureRep(texturedata->texture, bpp, rect->x, rect->y, rect->w, rect->h, pixels, pitch) < 0) {
        return -1;
    }
#if SDL_HAVE_YUV
    if (texturedata->yuv) {
        /* Skip to the correct offset into the next texture */
        pixels = (const void *)((const Uint8 *)pixels + rect->h * pitch);

        if (!texturedata->vtexture) {
            /* NV12 and NV21: pairs of U and V, as many bytes a row as Y */
            return XBOX360_UpdateTextureRep(texturedata->utexture, 2, rect->x / 2, rect->y / 2, (rect->w + 1) / 2, (rect->h + 1) / 2,
                                            pixels, 2 * ((pitch + 1) / 2));
        }

        if (XBOX360_UpdateTextureRep(texture->format == SDL_PIXELFORMAT_YV12 ? texturedata->vtexture : texturedata->utexture, 1, rect->x / 2, rect->y / 2, (rect->w + 1) / 2, (rect->h + 1) / 2, pixels, (pitch + 1) / 2) < 0) {
            return -1;
        }

        /* Skip to the correct offset into the next texture */
        pixels = (const void *)((const Uint8 *)pixels + ((rect->h + 1) / 2) * ((pitch + 1) / 2));
        if (XBOX360_UpdateTextureRep(texture->format == SDL_PIXELFORMAT_YV12 ? texturedata->utexture : texturedata->vtexture, 1, rect->x / 2, (rect->y + 1) / 2, (rect->w + 1) / 2, (rect->h + 1) / 2, pixels, (pitch + 1) / 2) < 0) {
            return -1;
        }
    }
#endif
    return 0;
}

#if SDL_HAVE_YUV
static int XBOX360_UpdateTextureYUV(SDL_Renderer *renderer, SDL_Texture *texture,
                                    const SDL_Rect *rect,
                                    const Uint8 *Yplane, int Ypitch,
                                    const Uint8 *Uplane, int Upitch,
                                    const Uint8 *Vplane, int Vpitch)
{
    XBOX360_TextureData *texturedata = (XBOX360_TextureData *)texture->driverdata;

    if (!texturedata) {
        return SDL_SetError("Texture is not currently available");
    }
    XBOX360_PrepareWrite((XBOX360_RenderData *)renderer->driverdata, texture, rect);

    if (XBOX360_UpdateTextureRep(texturedata->texture, 1, rect->x, rect->y, rect->w, rect->h, Yplane, Ypitch) < 0) {
        return -1;
    }
    if (XBOX360_UpdateTextureRep(texturedata->utexture, 1, rect->x / 2, rect->y / 2, (rect->w + 1) / 2, (rect->h + 1) / 2, Uplane, Upitch) < 0) {
        return -1;
    }
    if (XBOX360_UpdateTextureRep(texturedata->vtexture, 1, rect->x / 2, rect->y / 2, (rect->w + 1) / 2, (rect->h + 1) / 2, Vplane, Vpitch) < 0) {
        return -1;
    }
    return 0;
}

static int XBOX360_UpdateTextureNV(SDL_Renderer *renderer, SDL_Texture *texture,
                                   const SDL_Rect *rect,
                                   const Uint8 *Yplane, int Ypitch,
                                   const Uint8 *UVplane, int UVpitch)
{
    XBOX360_TextureData *texturedata = (XBOX360_TextureData *)texture->driverdata;

    if (!texturedata) {
        return SDL_SetError("Texture is not currently available");
    }
    XBOX360_PrepareWrite((XBOX360_RenderData *)renderer->driverdata, texture, rect);

    if (XBOX360_UpdateTextureRep(texturedata->texture, 1, rect->x, rect->y, rect->w, rect->h, Yplane, Ypitch) < 0) {
        return -1;
    }
    return XBOX360_UpdateTextureRep(texturedata->utexture, 2, rect->x / 2, rect->y / 2, (rect->w + 1) / 2, (rect->h + 1) / 2, UVplane, UVpitch);
}
#endif

/* SDL keeps a texture in a format the renderer doesn't list in a texture
   of a listed format, which it converts into when it's unlocked. Some of
   its conversions write a byte at a time, and write some bytes twice,
   which is very slow in texture memory (the CPU combines writes to it
   only when they're in order), so those textures are locked through a
   copy in normal memory. This returns the texture it stands in for. */
static SDL_Texture *XBOX360_StandsInFor(SDL_Renderer *renderer, SDL_Texture *texture)
{
    SDL_Texture *other;

    for (other = renderer->textures; other; other = other->next) {
        if (other->native == texture) {
            return other;
        }
    }
    return NULL;
}

/* The copy is converted into from the other texture's pixels, which are as
   large and as aligned. If the source and destination of each pixel were
   the same distance into a 4 KB page, they'd compete for the same cache
   lines and conversions would be several times slower (47 ms instead of
   13 for RGBX8888 at 1280x720), so the copy starts 2 KB and a cache line
   further into a page than the source. */
static Uint8 *XBOX360_AllocStandInPixels(XBOX360_TextureData *texturedata, const void *source, size_t size)
{
    const size_t page = 4096, offset = 2048 + 128;
    Uint8 *allocation = (Uint8 *)SDL_malloc(size + page);

    if (!allocation) {
        return NULL;
    }
    texturedata->pixels_allocation = allocation;
    return allocation + (((uintptr_t)source + offset - (uintptr_t)allocation) & (page - 1));
}

static int XBOX360_LockTexture(SDL_Renderer *renderer, SDL_Texture *texture,
                               const SDL_Rect *rect, void **pixels, int *pitch)
{
    XBOX360_TextureData *texturedata = (XBOX360_TextureData *)texture->driverdata;

    if (!texturedata) {
        return SDL_SetError("Texture is not currently available");
    }
    texturedata->locked_rect = *rect;
    texturedata->staged = SDL_FALSE;

#if SDL_HAVE_YUV
    if (texturedata->yuv) {
        /* It's more efficient to upload directly... */
        if (!texturedata->pixels) {
            texturedata->pitch = texture->w;
            texturedata->pixels = (Uint8 *)SDL_malloc((size_t)texture->h * texturedata->pitch +
                                                      (size_t)((texture->h + 1) / 2) * ((texturedata->pitch + 1) / 2) * 2);
            if (!texturedata->pixels) {
                return SDL_OutOfMemory();
            }
        }
        texturedata->staged = SDL_TRUE;
    } else
#endif
    {
        SDL_Texture *original = XBOX360_StandsInFor(renderer, texture);

        if (original) {
            if (!texturedata->pixels) {
                texturedata->pitch = texture->w * SDL_BYTESPERPIXEL(texture->format);
                texturedata->pixels = XBOX360_AllocStandInPixels(texturedata, original->pixels,
                                                                 (size_t)texture->h * texturedata->pitch);
                if (!texturedata->pixels) {
                    return SDL_OutOfMemory();
                }
            }
            texturedata->staged = SDL_TRUE;
        }
    }

    if (texturedata->staged) {
        *pixels = (void *)(texturedata->pixels + rect->y * texturedata->pitch +
                           rect->x * SDL_BYTESPERPIXEL(texture->format));
        *pitch = texturedata->pitch;
    } else {
        RECT d3drect;
        D3DLOCKED_RECT locked;

        d3drect.left = rect->x;
        d3drect.right = (LONG)rect->x + rect->w;
        d3drect.top = rect->y;
        d3drect.bottom = (LONG)rect->y + rect->h;
        if (XBOX360_IsPackedYUV(texture->format)) {
            d3drect.right = (d3drect.right + 1) & ~1; /* whole pairs of pixels */
        }

        XBOX360_PrepareWrite((XBOX360_RenderData *)renderer->driverdata, texture, rect);
        D3DResource_BlockUntilNotBusy((D3DResource *)texturedata->texture);
        SDL_zero(locked);
        IDirect3DTexture9_LockRect(texturedata->texture, 0, &locked, &d3drect, 0);
        if (!locked.pBits) {
            return SDL_SetError("LockRect() failed");
        }
        *pixels = locked.pBits;
        *pitch = locked.Pitch;
    }
    return 0;
}

static void XBOX360_UnlockTexture(SDL_Renderer *renderer, SDL_Texture *texture)
{
    XBOX360_TextureData *texturedata = (XBOX360_TextureData *)texture->driverdata;

    if (!texturedata) {
        return;
    }
    if (texturedata->staged) {
        const SDL_Rect *rect = &texturedata->locked_rect;
        void *pixels = (void *)(texturedata->pixels + rect->y * texturedata->pitch +
                                rect->x * SDL_BYTESPERPIXEL(texture->format));
        texturedata->staged = SDL_FALSE;
        XBOX360_UpdateTexture(renderer, texture, rect, pixels, texturedata->pitch);
    } else {
        IDirect3DTexture9_UnlockRect(texturedata->texture, 0);
    }
}

static void XBOX360_SetTextureScaleMode(SDL_Renderer *renderer, SDL_Texture *texture, SDL_ScaleMode scaleMode)
{
    XBOX360_TextureData *texturedata = (XBOX360_TextureData *)texture->driverdata;

    if (!texturedata) {
        return;
    }
    texturedata->scaleMode = (scaleMode == SDL_ScaleModeNearest) ? D3DTEXF_POINT : D3DTEXF_LINEAR;
}

static int XBOX360_SetRenderTarget(SDL_Renderer *renderer, SDL_Texture *texture)
{
    /* The target is bound when drawing (see XBOX360_ActivateRenderer()) */
    if (texture && !texture->driverdata) {
        return SDL_SetError("Texture is not currently available");
    }
    return 0;
}

static int XBOX360_QueueNoOp(SDL_Renderer *renderer, SDL_RenderCommand *cmd)
{
    return 0; /* nothing to do in this backend. */
}

static int XBOX360_QueueDrawPoints(SDL_Renderer *renderer, SDL_RenderCommand *cmd, const SDL_FPoint *points, int count)
{
    const DWORD color = D3DCOLOR_ARGB(cmd->data.draw.a, cmd->data.draw.r, cmd->data.draw.g, cmd->data.draw.b);
    const size_t vertslen = count * sizeof(Vertex);
    Vertex *verts = (Vertex *)SDL_AllocateRenderVertices(renderer, vertslen, 0, &cmd->data.draw.first);
    int i;

    if (!verts) {
        return -1;
    }

    SDL_memset(verts, '\0', vertslen);
    cmd->data.draw.count = count;

    for (i = 0; i < count; i++, verts++, points++) {
        verts->x = points->x;
        verts->y = points->y;
        verts->color = color;
    }

    return 0;
}

static int XBOX360_QueueGeometry(SDL_Renderer *renderer, SDL_RenderCommand *cmd, SDL_Texture *texture,
                                 const float *xy, int xy_stride, const SDL_Color *color, int color_stride, const float *uv, int uv_stride,
                                 int num_vertices, const void *indices, int num_indices, int size_indices,
                                 float scale_x, float scale_y)
{
    int i;
    int count = indices ? num_indices : num_vertices;
    Vertex *verts = (Vertex *)SDL_AllocateRenderVertices(renderer, count * sizeof(Vertex), 0, &cmd->data.draw.first);

    if (!verts) {
        return -1;
    }

    cmd->data.draw.count = count;
    size_indices = indices ? size_indices : 0;

    for (i = 0; i < count; i++) {
        int j;
        float *xy_;
        SDL_Color col_;
        if (size_indices == 4) {
            j = ((const Uint32 *)indices)[i];
        } else if (size_indices == 2) {
            j = ((const Uint16 *)indices)[i];
        } else if (size_indices == 1) {
            j = ((const Uint8 *)indices)[i];
        } else {
            j = i;
        }

        xy_ = (float *)((char *)xy + j * xy_stride);
        col_ = *(SDL_Color *)((char *)color + j * color_stride);

        verts->x = xy_[0] * scale_x - 0.5f;
        verts->y = xy_[1] * scale_y - 0.5f;
        verts->z = 0.0f;
        verts->color = D3DCOLOR_ARGB(col_.a, col_.r, col_.g, col_.b);

        if (texture) {
            float *uv_ = (float *)((char *)uv + j * uv_stride);
            verts->u = uv_[0];
            verts->v = uv_[1];
        } else {
            verts->u = 0.0f;
            verts->v = 0.0f;
        }

        verts += 1;
    }
    return 0;
}

/* Rectangles and copies are quads of four vertices, in this order:
   top left, top right, bottom right, bottom left */
static void XBOX360_SetQuad(Vertex *verts, const float *xy, const float *uv, DWORD color)
{
    int i;

    for (i = 0; i < 4; ++i, ++verts) {
        verts->x = xy[i * 2] - 0.5f;
        verts->y = xy[i * 2 + 1] - 0.5f;
        verts->z = 0.0f;
        verts->color = color;
        verts->u = uv[i * 2];
        verts->v = uv[i * 2 + 1];
    }
}

static void XBOX360_GetRectCorners(const SDL_FRect *rect, float *xy)
{
    xy[0] = rect->x;
    xy[1] = rect->y;
    xy[2] = rect->x + rect->w;
    xy[3] = rect->y;
    xy[4] = rect->x + rect->w;
    xy[5] = rect->y + rect->h;
    xy[6] = rect->x;
    xy[7] = rect->y + rect->h;
}

static int XBOX360_QueueFillRects(SDL_Renderer *renderer, SDL_RenderCommand *cmd, const SDL_FRect *rects, int count)
{
    Vertex *verts = (Vertex *)SDL_AllocateRenderVertices(renderer, count * 4 * sizeof(Vertex), 0, &cmd->data.draw.first);
    const DWORD color = D3DCOLOR_ARGB(cmd->data.draw.a, cmd->data.draw.r, cmd->data.draw.g, cmd->data.draw.b);
    static const float uv[8] = { 0.0f };
    int i;

    if (!verts) {
        return -1;
    }
    cmd->data.draw.count = count * 4;
    for (i = 0; i < count; ++i, verts += 4) {
        float xy[8];

        XBOX360_GetRectCorners(&rects[i], xy);
        XBOX360_SetQuad(verts, xy, uv, color);
    }
    return 0;
}

static void XBOX360_GetTextureCoords(const SDL_Texture *texture, const SDL_Rect *srcrect, float *uv)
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

static int XBOX360_QueueCopy(SDL_Renderer *renderer, SDL_RenderCommand *cmd, SDL_Texture *texture,
                             const SDL_Rect *srcrect, const SDL_FRect *dstrect)
{
    Vertex *verts = (Vertex *)SDL_AllocateRenderVertices(renderer, 4 * sizeof(Vertex), 0, &cmd->data.draw.first);
    float xy[8], uv[8];

    if (!verts) {
        return -1;
    }
    cmd->data.draw.count = 4;
    XBOX360_GetRectCorners(dstrect, xy);
    XBOX360_GetTextureCoords(texture, srcrect, uv);
    XBOX360_SetQuad(verts, xy, uv, D3DCOLOR_ARGB(cmd->data.draw.a, cmd->data.draw.r, cmd->data.draw.g, cmd->data.draw.b));
    return 0;
}

static int XBOX360_QueueCopyEx(SDL_Renderer *renderer, SDL_RenderCommand *cmd, SDL_Texture *texture,
                               const SDL_Rect *srcrect, const SDL_FRect *dstrect,
                               const double angle, const SDL_FPoint *center, const SDL_RendererFlip flip,
                               float scale_x, float scale_y)
{
    Vertex *verts = (Vertex *)SDL_AllocateRenderVertices(renderer, 4 * sizeof(Vertex), 0, &cmd->data.draw.first);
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
    XBOX360_GetTextureCoords(texture, srcrect, uv);
    XBOX360_SetQuad(verts, xy, uv, D3DCOLOR_ARGB(cmd->data.draw.a, cmd->data.draw.r, cmd->data.draw.g, cmd->data.draw.b));
    return 0;
}

static int SetupTextureState(XBOX360_RenderData *data, SDL_Texture *texture, D3DPixelShader **shader)
{
    XBOX360_TextureData *texturedata = (XBOX360_TextureData *)texture->driverdata;

    if (!texturedata) {
        return SDL_SetError("Texture is not currently available");
    }

    XBOX360_SetSampler(data, 0, texturedata->scaleMode);
    IDirect3DDevice9_SetTexture(data->device, 0, (D3DBaseTexture *)texturedata->texture);
    *shader = data->shaders[texturedata->shader];

#if SDL_HAVE_YUV
    if (texturedata->shader != SHADER_TEXTURE) {
        const float *constants = XBOX360_GetYUVConstants(texture);

        if (!constants) {
            return SDL_SetError("Unsupported YUV conversion mode");
        }
        IDirect3DDevice9_SetPixelShaderConstantF(data->device, 0, constants, 4);
    }
    if (texturedata->utexture) {
        XBOX360_SetSampler(data, 1, texturedata->scaleMode);
        IDirect3DDevice9_SetTexture(data->device, 1, (D3DBaseTexture *)texturedata->utexture);
    }
    if (texturedata->vtexture) {
        XBOX360_SetSampler(data, 2, texturedata->scaleMode);
        IDirect3DDevice9_SetTexture(data->device, 2, (D3DBaseTexture *)texturedata->vtexture);
    }
#endif
    return 0;
}

static int SetDrawState(XBOX360_RenderData *data, const SDL_RenderCommand *cmd)
{
    SDL_Texture *texture = cmd->data.draw.texture;
    const SDL_BlendMode blend = cmd->data.draw.blend;

    if (!data->drawstate.texture_valid || texture != data->drawstate.texture) {
        D3DPixelShader *shader = data->shaders[SHADER_SOLID];

        IDirect3DDevice9_SetTexture(data->device, 0, NULL);
        IDirect3DDevice9_SetTexture(data->device, 1, NULL);
        IDirect3DDevice9_SetTexture(data->device, 2, NULL);
        if (texture && SetupTextureState(data, texture, &shader) < 0) {
            return -1;
        }

        if (shader != data->drawstate.shader) {
            IDirect3DDevice9_SetPixelShader(data->device, shader);
            data->drawstate.shader = shader;
        }

        data->drawstate.texture = texture;
        data->drawstate.texture_valid = SDL_TRUE;
    } else if (texture) {
        /* The scale mode might have changed */
        XBOX360_TextureData *texturedata = (XBOX360_TextureData *)texture->driverdata;
        XBOX360_SetSampler(data, 0, texturedata->scaleMode);
#if SDL_HAVE_YUV
        if (texturedata->utexture) {
            XBOX360_SetSampler(data, 1, texturedata->scaleMode);
        }
        if (texturedata->vtexture) {
            XBOX360_SetSampler(data, 2, texturedata->scaleMode);
        }
#endif
    }

    if (blend != data->drawstate.blend) {
        if (blend == SDL_BLENDMODE_NONE) {
            IDirect3DDevice9_SetRenderState(data->device, D3DRS_ALPHABLENDENABLE, FALSE);
        } else {
            IDirect3DDevice9_SetRenderState(data->device, D3DRS_ALPHABLENDENABLE, TRUE);
            IDirect3DDevice9_SetRenderState(data->device, D3DRS_SRCBLEND,
                                            GetBlendFunc(SDL_GetBlendModeSrcColorFactor(blend)));
            IDirect3DDevice9_SetRenderState(data->device, D3DRS_DESTBLEND,
                                            GetBlendFunc(SDL_GetBlendModeDstColorFactor(blend)));
            IDirect3DDevice9_SetRenderState(data->device, D3DRS_BLENDOP,
                                            GetBlendEquation(SDL_GetBlendModeColorOperation(blend)));
            IDirect3DDevice9_SetRenderState(data->device, D3DRS_SRCBLENDALPHA,
                                            GetBlendFunc(SDL_GetBlendModeSrcAlphaFactor(blend)));
            IDirect3DDevice9_SetRenderState(data->device, D3DRS_DESTBLENDALPHA,
                                            GetBlendFunc(SDL_GetBlendModeDstAlphaFactor(blend)));
            IDirect3DDevice9_SetRenderState(data->device, D3DRS_BLENDOPALPHA,
                                            GetBlendEquation(SDL_GetBlendModeAlphaOperation(blend)));
        }

        data->drawstate.blend = blend;
    }

    if (data->drawstate.viewport_dirty) {
        const SDL_Rect *viewport = &data->drawstate.viewport;
        D3DVIEWPORT9 d3dviewport;
        d3dviewport.X = viewport->x;
        d3dviewport.Y = viewport->y;
        d3dviewport.Width = viewport->w;
        d3dviewport.Height = viewport->h;
        d3dviewport.MinZ = 0.0f;
        d3dviewport.MaxZ = 1.0f;
        IDirect3DDevice9_SetViewport(data->device, &d3dviewport);

        if (viewport->w && viewport->h) {
            XBOX360_SetProjection(data, viewport->w, viewport->h);
        }

        data->drawstate.viewport_dirty = SDL_FALSE;
    }

    if (data->drawstate.cliprect_enabled_dirty) {
        IDirect3DDevice9_SetRenderState(data->device, D3DRS_SCISSORTESTENABLE, data->drawstate.cliprect_enabled ? TRUE : FALSE);
        data->drawstate.cliprect_enabled_dirty = SDL_FALSE;
    }

    if (data->drawstate.cliprect_dirty) {
        const SDL_Rect *viewport = &data->drawstate.viewport;
        const SDL_Rect *rect = &data->drawstate.cliprect;
        RECT d3drect;
        d3drect.left = (LONG)viewport->x + rect->x;
        d3drect.top = (LONG)viewport->y + rect->y;
        d3drect.right = (LONG)viewport->x + rect->x + rect->w;
        d3drect.bottom = (LONG)viewport->y + rect->y + rect->h;
        IDirect3DDevice9_SetScissorRect(data->device, &d3drect);
        data->drawstate.cliprect_dirty = SDL_FALSE;
    }

    return 0;
}

/* The primitive a draw command's vertices make (lines are drawn apart) */
static D3DPRIMITIVETYPE XBOX360_GetPrimitive(const SDL_RenderCommand *cmd)
{
    switch (cmd->command) {
    case SDL_RENDERCMD_DRAW_POINTS:
        return D3DPT_POINTLIST;
    case SDL_RENDERCMD_FILL_RECTS:
    case SDL_RENDERCMD_COPY:
    case SDL_RENDERCMD_COPY_EX:
        return D3DPT_QUADLIST;
    case SDL_RENDERCMD_GEOMETRY:
        return D3DPT_TRIANGLELIST;
    default:
        return D3DPT_FORCE_DWORD;
    }
}

/* Merges the following draws of the same primitive and state into this
   one, returning the last command merged; *count gets the vertices of them
   all, which follow one another. Draw color changes in between don't
   matter, the color is in the vertices. */
static SDL_RenderCommand *XBOX360_MergeCommands(SDL_RenderCommand *cmd, size_t *count)
{
    const D3DPRIMITIVETYPE primitive = XBOX360_GetPrimitive(cmd);
    SDL_RenderCommand *last = cmd;
    SDL_RenderCommand *next;

    *count = cmd->data.draw.count;
    for (next = cmd->next; next; next = next->next) {
        if (next->command == SDL_RENDERCMD_SETDRAWCOLOR || next->command == SDL_RENDERCMD_NO_OP) {
            continue;
        }
        if (XBOX360_GetPrimitive(next) != primitive ||
            next->data.draw.texture != cmd->data.draw.texture ||
            next->data.draw.blend != cmd->data.draw.blend ||
            next->data.draw.first != cmd->data.draw.first + *count * sizeof(Vertex)) {
            break;
        }
        *count += next->data.draw.count;
        last = next;
    }
    return last;
}

static int XBOX360_RunCommandQueue(SDL_Renderer *renderer, SDL_RenderCommand *cmd, void *vertices, size_t vertsize)
{
    XBOX360_RenderData *data = (XBOX360_RenderData *)renderer->driverdata;
    const SDL_bool istarget = renderer->target != NULL;

    if (XBOX360_ActivateRenderer(renderer, XBOX360_StartsWithClear(cmd)) < 0) {
        return -1;
    }

    while (cmd) {
        switch (cmd->command) {
        case SDL_RENDERCMD_SETDRAWCOLOR:
        {
            /* this is sent with each vertex */
            break;
        }

        case SDL_RENDERCMD_SETVIEWPORT:
        {
            SDL_Rect *viewport = &data->drawstate.viewport;
            if (SDL_memcmp(viewport, &cmd->data.viewport.rect, sizeof(cmd->data.viewport.rect)) != 0) {
                SDL_copyp(viewport, &cmd->data.viewport.rect);
                data->drawstate.viewport_dirty = SDL_TRUE;
                data->drawstate.cliprect_dirty = SDL_TRUE;
            }
            break;
        }

        case SDL_RENDERCMD_SETCLIPRECT:
        {
            const SDL_Rect *rect = &cmd->data.cliprect.rect;
            if (data->drawstate.cliprect_enabled != cmd->data.cliprect.enabled) {
                data->drawstate.cliprect_enabled = cmd->data.cliprect.enabled;
                data->drawstate.cliprect_enabled_dirty = SDL_TRUE;
            }

            if (SDL_memcmp(&data->drawstate.cliprect, rect, sizeof(*rect)) != 0) {
                SDL_copyp(&data->drawstate.cliprect, rect);
                data->drawstate.cliprect_dirty = SDL_TRUE;
            }
            break;
        }

        case SDL_RENDERCMD_CLEAR:
        {
            const DWORD color = D3DCOLOR_ARGB(cmd->data.color.a, cmd->data.color.r, cmd->data.color.g, cmd->data.color.b);
            const int backw = istarget ? renderer->target->w : (int)data->pparams.BackBufferWidth;
            const int backh = istarget ? renderer->target->h : (int)data->pparams.BackBufferHeight;
            D3DVIEWPORT9 wholeviewport = { 0, 0, 0, 0, 0.0f, 1.0f };

            if (data->drawstate.cliprect_enabled || data->drawstate.cliprect_enabled_dirty) {
                IDirect3DDevice9_SetRenderState(data->device, D3DRS_SCISSORTESTENABLE, FALSE);
                data->drawstate.cliprect_enabled_dirty = data->drawstate.cliprect_enabled;
            }

            /* Clear is defined to clear the entire render target */
            wholeviewport.Width = backw;
            wholeviewport.Height = backh;
            IDirect3DDevice9_SetViewport(data->device, &wholeviewport);
            data->drawstate.viewport_dirty = SDL_TRUE;
            IDirect3DDevice9_Clear(data->device, 0, NULL, D3DCLEAR_TARGET, color, 0.0f, 0);
            break;
        }

        case SDL_RENDERCMD_DRAW_POINTS:
        {
            size_t count;
            SDL_RenderCommand *last = XBOX360_MergeCommands(cmd, &count);
            const Vertex *verts = (Vertex *)(((Uint8 *)vertices) + cmd->data.draw.first);
            if (SetDrawState(data, cmd) == 0) {
                XBOX360_DrawUP(data, D3DPT_POINTLIST, verts, (UINT)count);
            }
            cmd = last;
            break;
        }

        case SDL_RENDERCMD_DRAW_LINES:
        {
            const size_t count = cmd->data.draw.count;
            const size_t first = cmd->data.draw.first;
            const Vertex *verts = (Vertex *)(((Uint8 *)vertices) + first);

            /* Direct3D has the same line rasterization semantics as GDI,
               so we need to close the endpoint of the line with a second draw call. */
            const SDL_bool close_endpoint = ((count == 2) || (verts[0].x != verts[count - 1].x) || (verts[0].y != verts[count - 1].y));

            if (SetDrawState(data, cmd) == 0) {
                XBOX360_DrawUP(data, D3DPT_LINESTRIP, verts, (UINT)count);
                if (close_endpoint) {
                    XBOX360_DrawUP(data, D3DPT_POINTLIST, &verts[count - 1], 1);
                }
            }
            break;
        }

        case SDL_RENDERCMD_FILL_RECTS:
        case SDL_RENDERCMD_COPY:
        case SDL_RENDERCMD_COPY_EX:
        case SDL_RENDERCMD_GEOMETRY:
        {
            size_t count;
            SDL_RenderCommand *last = XBOX360_MergeCommands(cmd, &count);
            const Vertex *verts = (Vertex *)(((Uint8 *)vertices) + cmd->data.draw.first);
            if (SetDrawState(data, cmd) == 0) {
                XBOX360_DrawUP(data, XBOX360_GetPrimitive(cmd), verts, (UINT)count);
            }
            cmd = last;
            break;
        }

        case SDL_RENDERCMD_NO_OP:
            break;
        }

        cmd = cmd->next;
    }

    return 0;
}

static SDL_INLINE void XBOX360_ReorderPixel(Uint8 *pixel, const Uint8 *order)
{
    const Uint8 bytes[5] = { pixel[0], pixel[1], pixel[2], pixel[3], 0 };

    pixel[0] = bytes[order[0]];
    pixel[1] = bytes[order[1]];
    pixel[2] = bytes[order[2]];
    pixel[3] = bytes[order[3]];
}

/* Reorders ARGB8888 pixels in place into another 32-bit format (with a
   zero byte where the format has no alpha, as SDL's conversions have) */
/* Rows untiled and reordered at a time when reading pixels (160 KB at
   1280 wide, which stays in the cache) */
#define XBOX360_READ_BAND 32

static void XBOX360_ReorderARGB(Uint32 format, void *pixels, int w, int h, int pitch)
{
    /* Where each byte comes from, for each format; 16 is a zero byte (for
       4 pixels; the first 4 entries are for one, with 4 as the zero) */
    static const __declspec(align(16)) Uint8 abgr[16] = { 0, 3, 2, 1, 4, 7, 6, 5, 8, 11, 10, 9, 12, 15, 14, 13 };
    static const __declspec(align(16)) Uint8 rgba[16] = { 1, 2, 3, 0, 5, 6, 7, 4, 9, 10, 11, 8, 13, 14, 15, 12 };
    static const __declspec(align(16)) Uint8 bgra[16] = { 3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12 };
    static const __declspec(align(16)) Uint8 xrgb[16] = { 16, 1, 2, 3, 16, 5, 6, 7, 16, 9, 10, 11, 16, 13, 14, 15 };
    static const __declspec(align(16)) Uint8 xbgr[16] = { 16, 3, 2, 1, 16, 7, 6, 5, 16, 11, 10, 9, 16, 15, 14, 13 };
    static const __declspec(align(16)) Uint8 rgbx[16] = { 1, 2, 3, 16, 5, 6, 7, 16, 9, 10, 11, 16, 13, 14, 15, 16 };
    static const __declspec(align(16)) Uint8 bgrx[16] = { 3, 2, 1, 16, 7, 6, 5, 16, 11, 10, 9, 16, 15, 14, 13, 16 };
    const Uint8 *order;
    Uint8 single[4];
    __vector4 control;
    const __vector4 zero = __vzero();
    int i, x, y;

    switch (format) {
    case SDL_PIXELFORMAT_ABGR8888:
        order = abgr;
        break;
    case SDL_PIXELFORMAT_RGBA8888:
        order = rgba;
        break;
    case SDL_PIXELFORMAT_BGRA8888:
        order = bgra;
        break;
    case SDL_PIXELFORMAT_RGB888:
        order = xrgb;
        break;
    case SDL_PIXELFORMAT_BGR888:
        order = xbgr;
        break;
    case SDL_PIXELFORMAT_RGBX8888:
        order = rgbx;
        break;
    case SDL_PIXELFORMAT_BGRX8888:
        order = bgrx;
        break;
    default:
        return;
    }
    control = __lvx(order, 0);
    for (i = 0; i < 4; ++i) {
        single[i] = (order[i] == 16) ? 4 : order[i];
    }

    for (y = 0; y < h; ++y) {
        Uint8 *row = (Uint8 *)pixels + y * pitch;
        const int bytes = w * 4;
        /* One pixel at a time up to a 16 byte boundary, then 4 at a time */
        const int aligned = SDL_min((int)((16 - ((uintptr_t)row & 15)) & 15), bytes);
        for (x = 0; x < aligned; x += 4) {
            XBOX360_ReorderPixel(row + x, single);
        }
        for (; x + 16 <= bytes; x += 16) {
            __stvx(__vperm(__lvx(row, x), zero, control), row, x);
        }
        for (; x < bytes; x += 4) {
            XBOX360_ReorderPixel(row + x, single);
        }
    }
}

static int XBOX360_RenderReadPixels(SDL_Renderer *renderer, const SDL_Rect *rect,
                                    Uint32 format, void *pixels, int pitch)
{
    XBOX360_RenderData *data = (XBOX360_RenderData *)renderer->driverdata;
    D3DTexture *texture;
    D3DSURFACE_DESC desc;
    D3DLOCKED_RECT locked;
    RECT d3drect;
    const SDL_bool direct = (format == SDL_PIXELFORMAT_ARGB8888 || format == SDL_PIXELFORMAT_ABGR8888 ||
                             format == SDL_PIXELFORMAT_RGBA8888 || format == SDL_PIXELFORMAT_BGRA8888 ||
                             format == SDL_PIXELFORMAT_RGB888 || format == SDL_PIXELFORMAT_BGR888 ||
                             format == SDL_PIXELFORMAT_RGBX8888 || format == SDL_PIXELFORMAT_BGRX8888) &&
                            (((uintptr_t)pixels | (uintptr_t)pitch) & 3) == 0;
    const int linear_pitch = direct ? pitch : rect->w * 4;
    void *linear;
    int band, status = 0;

    if (XBOX360_ActivateRenderer(renderer, SDL_FALSE) < 0) {
        return -1;
    }

    /* Copy the EDRAM contents to the target's texture and read from there */
    XBOX360_SaveTarget(data);
    if (renderer->target) {
        texture = ((XBOX360_TextureData *)renderer->target->driverdata)->texture;
    } else {
        texture = data->backbuffer_copy;
    }

    /* The 32-bit RGB formats are untiled straight into the pixels and
       reordered there */
    if (direct) {
        linear = pixels;
    } else {
        linear = SDL_malloc((size_t)linear_pitch * rect->h);
        if (!linear) {
            return SDL_OutOfMemory();
        }
    }

    d3drect.left = rect->x;
    d3drect.right = (LONG)rect->x + rect->w;

    XBOX360_UnsetTextures(data);
    D3DResource_BlockUntilNotBusy((D3DResource *)texture);
    SDL_zero(locked);
    IDirect3DTexture9_LockRect(texture, 0, &locked, NULL, D3DLOCK_READONLY);
    if (!locked.pBits) {
        if (!direct) {
            SDL_free(linear);
        }
        return SDL_SetError("LockRect() failed");
    }

    /* Resolve destinations are tiled. Untiling takes about 19 ms for
       1280x720, whether it reads texture memory or a copy in normal memory.
       It's done in bands, which are reordered while they're in the cache. */
    IDirect3DTexture9_GetLevelDesc(texture, 0, &desc);
    for (band = 0; band < rect->h; band += XBOX360_READ_BAND) {
        const int rows = SDL_min(XBOX360_READ_BAND, rect->h - band);
        Uint8 *dest = (Uint8 *)linear + (size_t)band * linear_pitch;

        d3drect.top = (LONG)rect->y + band;
        d3drect.bottom = d3drect.top + rows;
        XGUntileTextureLevel(desc.Width, desc.Height, 0, XGGetGpuFormat(desc.Format), XBOX360_TileFlags(texture),
                             dest, linear_pitch, NULL, locked.pBits, &d3drect);
        if (direct) {
            XBOX360_ReorderARGB(format, dest, rect->w, rows, pitch);
        }
    }

    IDirect3DTexture9_UnlockRect(texture, 0);

    if (!direct) {
        status = SDL_ConvertPixels(rect->w, rect->h,
                                   SDL_PIXELFORMAT_ARGB8888, linear, linear_pitch,
                                   format, pixels, pitch);
        SDL_free(linear);
    }

    return status;
}

static int XBOX360_RenderPresent(SDL_Renderer *renderer)
{
    XBOX360_RenderData *data = (XBOX360_RenderData *)renderer->driverdata;

    /* Present always shows the backbuffer */
    XBOX360_BindTarget(data, NULL, SDL_FALSE);

    if (!data->beginScene) {
        IDirect3DDevice9_EndScene(data->device);
        data->beginScene = SDL_TRUE;
    }

    /* Resolves the backbuffer to the front buffer and flips */
    IDirect3DDevice9_Present(data->device, NULL, NULL, NULL, NULL);
    data->render_thread = GetCurrentThreadId();

    /* The backbuffer contents are undefined after presenting, and the
       targets' contents were resolved when they were left */
    data->backbuffer_saved = SDL_FALSE;
    data->edram_upper = NULL;
    return 0;
}

static void XBOX360_DestroyTexture(SDL_Renderer *renderer, SDL_Texture *texture)
{
    XBOX360_RenderData *renderdata = (XBOX360_RenderData *)renderer->driverdata;
    XBOX360_TextureData *data = (XBOX360_TextureData *)texture->driverdata;

    if (!data) {
        return;
    }

    if (renderdata->edram_owner == texture) {
        /* Don't keep a surface that's about to be released bound */
        XBOX360_ForgetTarget(renderdata, texture);
        XBOX360_BindTarget(renderdata, NULL, SDL_FALSE);
    }
    XBOX360_ForgetTarget(renderdata, texture);
    XBOX360_UnsetTextures(renderdata);

    /* Make sure the GPU is done with the resources before releasing them */
    if (data->texture) {
        D3DResource_BlockUntilNotBusy((D3DResource *)data->texture);
        IDirect3DTexture9_Release(data->texture);
    }
    if (data->spare) {
        D3DResource_BlockUntilNotBusy((D3DResource *)data->spare);
        IDirect3DTexture9_Release(data->spare);
    }
    if (data->surface) {
        IDirect3DSurface9_Release(data->surface);
    }
#if SDL_HAVE_YUV
    if (data->utexture) {
        D3DResource_BlockUntilNotBusy((D3DResource *)data->utexture);
        IDirect3DTexture9_Release(data->utexture);
    }
    if (data->vtexture) {
        D3DResource_BlockUntilNotBusy((D3DResource *)data->vtexture);
        IDirect3DTexture9_Release(data->vtexture);
    }
    if (data->uspare) {
        D3DResource_BlockUntilNotBusy((D3DResource *)data->uspare);
        IDirect3DTexture9_Release(data->uspare);
    }
    if (data->vspare) {
        D3DResource_BlockUntilNotBusy((D3DResource *)data->vspare);
        IDirect3DTexture9_Release(data->vspare);
    }
#endif
    if (data->pixels_allocation) {
        SDL_free(data->pixels_allocation);
    } else {
        SDL_free(data->pixels);
    }
    SDL_free(data);
    texture->driverdata = NULL;
}

/* Shows the last frame again, for the system to draw its UI over it while
   SDL waits for that UI (see XBOX360_SetSystemUIFrameFunc()) */
static SDL_bool XBOX360_ShowSystemUIFrame(void *userdata)
{
    XBOX360_RenderData *data = (XBOX360_RenderData *)userdata;
    const SDL_bool in_scene = data->beginScene ? SDL_FALSE : SDL_TRUE;
    D3DTexture *front;

    if (GetCurrentThreadId() != data->render_thread) {
        return SDL_FALSE;
    }
    front = D3DDevice_GetFrontBuffer(data->device);
    if (!front) {
        return SDL_FALSE;
    }
    if (in_scene) {
        /* Swapping discards EDRAM: keep what's drawn of this frame (the
           targets' contents were resolved when they were left) */
        XBOX360_BindTarget(data, NULL, SDL_FALSE);
        XBOX360_SaveTarget(data);
        data->edram_upper = NULL;
        IDirect3DDevice9_EndScene(data->device);
    }
    IDirect3DDevice9_SynchronizeToPresentationInterval(data->device);
    IDirect3DDevice9_Swap(data->device, (D3DBaseTexture *)front, NULL);
    IDirect3DTexture9_Release(front);
    if (in_scene) {
        IDirect3DDevice9_BeginScene(data->device);
        XBOX360_DrawFullscreenTexture(data, data->backbuffer_copy, data->pparams.BackBufferWidth, data->pparams.BackBufferHeight);
    }
    return SDL_TRUE;
}

static void XBOX360_DestroyRenderer(SDL_Renderer *renderer)
{
    XBOX360_RenderData *data = (XBOX360_RenderData *)renderer->driverdata;

    if (data) {
        int i;

        XBOX360_SetSystemUIFrameFunc(NULL, NULL);

        if (data->device) {
            IDirect3DDevice9_SetVertexShader(data->device, NULL);
            IDirect3DDevice9_SetPixelShader(data->device, NULL);
            IDirect3DDevice9_SetVertexDeclaration(data->device, NULL);
            IDirect3DDevice9_SetTexture(data->device, 0, NULL);
            IDirect3DDevice9_SetTexture(data->device, 1, NULL);
            IDirect3DDevice9_SetTexture(data->device, 2, NULL);
            if (data->backbuffer) {
                IDirect3DDevice9_SetRenderTarget(data->device, 0, data->backbuffer);
            }
        }
        for (i = 0; i < SDL_arraysize(data->shaders); ++i) {
            if (data->shaders[i]) {
                IDirect3DPixelShader9_Release(data->shaders[i]);
            }
        }
        if (data->vertex_shader) {
            IDirect3DVertexShader9_Release(data->vertex_shader);
        }
        if (data->vertex_decl) {
            IDirect3DVertexDeclaration9_Release(data->vertex_decl);
        }
        if (data->backbuffer_copy) {
            IDirect3DTexture9_Release(data->backbuffer_copy);
        }
        if (data->backbuffer) {
            IDirect3DSurface9_Release(data->backbuffer);
        }
        if (data->device) {
            IDirect3DDevice9_Release(data->device);
        }
        if (data->d3d) {
            IDirect3D9_Release(data->d3d);
        }
        SDL_free(data);
    }
}

static int XBOX360_SetVSync(SDL_Renderer *renderer, const int vsync)
{
    XBOX360_RenderData *data = (XBOX360_RenderData *)renderer->driverdata;

    if (vsync) {
        data->pparams.PresentationInterval = D3DPRESENT_INTERVAL_ONE;
        renderer->info.flags |= SDL_RENDERER_PRESENTVSYNC;
    } else {
        data->pparams.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
        renderer->info.flags &= ~SDL_RENDERER_PRESENTVSYNC;
    }
    IDirect3DDevice9_SetRenderState(data->device, D3DRS_PRESENTINTERVAL, data->pparams.PresentationInterval);
    return 0;
}

static int XBOX360_CreateRenderer(SDL_Renderer *renderer, SDL_Window *window, Uint32 flags)
{
    XBOX360_RenderData *data;
    HRESULT result;
    int w, h, i;
    static const DWORD *shader_code[NUM_SHADERS] = {
        XBOX360_PS_Solid,
        XBOX360_PS_Texture,
        XBOX360_PS_YUV_Planar,
        XBOX360_PS_YUV_NV,
        XBOX360_PS_YUV_Packed
    };

    data = (XBOX360_RenderData *)SDL_calloc(1, sizeof(*data));
    if (!data) {
        return SDL_OutOfMemory();
    }

    renderer->GetOutputSize = XBOX360_GetOutputSize;
    renderer->SupportsBlendMode = XBOX360_SupportsBlendMode;
    renderer->CreateTexture = XBOX360_CreateTexture;
    renderer->UpdateTexture = XBOX360_UpdateTexture;
#if SDL_HAVE_YUV
    renderer->UpdateTextureYUV = XBOX360_UpdateTextureYUV;
    renderer->UpdateTextureNV = XBOX360_UpdateTextureNV;
#endif
    renderer->LockTexture = XBOX360_LockTexture;
    renderer->UnlockTexture = XBOX360_UnlockTexture;
    renderer->SetTextureScaleMode = XBOX360_SetTextureScaleMode;
    renderer->SetRenderTarget = XBOX360_SetRenderTarget;
    renderer->QueueSetViewport = XBOX360_QueueNoOp;
    renderer->QueueSetDrawColor = XBOX360_QueueNoOp; /* SetViewport and SetDrawColor are no-ops. */
    renderer->QueueDrawPoints = XBOX360_QueueDrawPoints;
    renderer->QueueDrawLines = XBOX360_QueueDrawPoints; /* lines and points queue vertices the same way. */
    renderer->QueueFillRects = XBOX360_QueueFillRects;
    renderer->QueueCopy = XBOX360_QueueCopy;
    renderer->QueueCopyEx = XBOX360_QueueCopyEx;
    renderer->QueueGeometry = XBOX360_QueueGeometry;
    renderer->RunCommandQueue = XBOX360_RunCommandQueue;
    renderer->RenderReadPixels = XBOX360_RenderReadPixels;
    renderer->RenderPresent = XBOX360_RenderPresent;
    renderer->DestroyTexture = XBOX360_DestroyTexture;
    renderer->DestroyRenderer = XBOX360_DestroyRenderer;
    renderer->SetVSync = XBOX360_SetVSync;
    renderer->info = XBOX360_RenderDriver.info;
    renderer->info.flags = (SDL_RENDERER_ACCELERATED | SDL_RENDERER_TARGETTEXTURE);
    renderer->driverdata = data;

    data->d3d = Direct3DCreate9(D3D_SDK_VERSION);
    if (!data->d3d) {
        XBOX360_DestroyRenderer(renderer);
        return SDL_SetError("Unable to create Direct3D interface");
    }

    SDL_GetWindowSizeInPixels(window, &w, &h);

    SDL_zero(data->pparams);
    data->pparams.BackBufferWidth = w;
    data->pparams.BackBufferHeight = h;
    data->pparams.BackBufferFormat = D3DFMT_A8R8G8B8;
    data->pparams.BackBufferCount = 1;
    data->pparams.MultiSampleType = D3DMULTISAMPLE_NONE;
    data->pparams.SwapEffect = D3DSWAPEFFECT_DISCARD;
    data->pparams.EnableAutoDepthStencil = FALSE;
    if (flags & SDL_RENDERER_PRESENTVSYNC) {
        data->pparams.PresentationInterval = D3DPRESENT_INTERVAL_ONE;
        renderer->info.flags |= SDL_RENDERER_PRESENTVSYNC;
    } else {
        data->pparams.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
    }

    result = IDirect3D9_CreateDevice(data->d3d, 0, D3DDEVTYPE_HAL, NULL,
                                     D3DCREATE_HARDWARE_VERTEXPROCESSING,
                                     &data->pparams, &data->device);
    if (FAILED(result) || !data->device) {
        data->device = NULL;
        XBOX360_DestroyRenderer(renderer);
        return XBOX360_SetError("CreateDevice()", result);
    }

    IDirect3DDevice9_GetRenderTarget(data->device, 0, &data->backbuffer);

    /* Holds the backbuffer contents while rendering to a texture (tiled, it is a Resolve destination) */
    result = IDirect3DDevice9_CreateTexture(data->device, w, h, 1, 0, D3DFMT_A8R8G8B8,
                                            D3DPOOL_DEFAULT, &data->backbuffer_copy, NULL);
    if (FAILED(result) || !data->backbuffer_copy) {
        data->backbuffer_copy = NULL;
        XBOX360_DestroyRenderer(renderer);
        return XBOX360_SetError("CreateTexture()", result);
    }

    result = IDirect3DDevice9_CreateVertexDeclaration(data->device, XBOX360_VertexElements, &data->vertex_decl);
    if (FAILED(result) || !data->vertex_decl) {
        data->vertex_decl = NULL;
        XBOX360_DestroyRenderer(renderer);
        return XBOX360_SetError("CreateVertexDeclaration()", result);
    }

    result = IDirect3DDevice9_CreateVertexShader(data->device, XBOX360_VS_Main, &data->vertex_shader);
    if (FAILED(result) || !data->vertex_shader) {
        data->vertex_shader = NULL;
        XBOX360_DestroyRenderer(renderer);
        return XBOX360_SetError("CreateVertexShader()", result);
    }

    for (i = 0; i < NUM_SHADERS; ++i) {
        result = IDirect3DDevice9_CreatePixelShader(data->device, shader_code[i], &data->shaders[i]);
        if (FAILED(result) || !data->shaders[i]) {
            data->shaders[i] = NULL;
            XBOX360_DestroyRenderer(renderer);
            return XBOX360_SetError("CreatePixelShader()", result);
        }
    }

    data->edram_owner = NULL;
    data->backbuffer_in_edram = SDL_TRUE;
    data->upper_base = XGSurfaceSize(w, h, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE);
    XBOX360_InitRenderState(data);

    data->render_thread = GetCurrentThreadId();
    XBOX360_SetSystemUIFrameFunc(XBOX360_ShowSystemUIFrame, data);

    return 0;
}

SDL_RenderDriver XBOX360_RenderDriver = {
    XBOX360_CreateRenderer,
    { "xbox360",
      (SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC | SDL_RENDERER_TARGETTEXTURE),
      16,
      { SDL_PIXELFORMAT_ARGB8888, SDL_PIXELFORMAT_RGB888, /* first, for SDL's own choices */
        SDL_PIXELFORMAT_ABGR8888, SDL_PIXELFORMAT_BGR888, SDL_PIXELFORMAT_RGBA8888, SDL_PIXELFORMAT_BGRA8888,
        SDL_PIXELFORMAT_RGB565, SDL_PIXELFORMAT_ARGB1555, SDL_PIXELFORMAT_RGB555, SDL_PIXELFORMAT_ARGB4444,
        SDL_PIXELFORMAT_YV12, SDL_PIXELFORMAT_IYUV, SDL_PIXELFORMAT_NV12, SDL_PIXELFORMAT_NV21,
        SDL_PIXELFORMAT_YUY2, SDL_PIXELFORMAT_UYVY }, /* as many as SDL_RendererInfo has room for */
      8192,
      8192 }
};

#endif /* SDL_VIDEO_RENDER_XBOX360 */

/* vi: set ts=4 sw=4 expandtab: */
