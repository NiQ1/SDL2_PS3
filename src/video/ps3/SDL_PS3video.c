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

#ifdef SDL_VIDEO_DRIVER_PS3

/* PS3 SDL video driver implementation, based on the PSL1GHT driver.

   Drawing normally goes through the PS3 (RSX) renderer, which SDL also uses to
   implement window surfaces. When framebuffer acceleration is disabled
   (SDL_HINT_FRAMEBUFFER_ACCELERATION=0), the window framebuffer is a buffer in
   main memory mapped into the RSX IO space instead: presenting it makes the RSX
   copy and scale it into a display buffer in local memory, then flip to it. */

#include "SDL_video.h"
#include "SDL_mouse.h"
#include "../SDL_sysvideo.h"
#include "../SDL_pixels_c.h"
#include "../../events/SDL_events_c.h"
#include "../../events/SDL_keyboard_c.h"

#include "SDL_PS3video.h"
#include "SDL_PS3events_c.h"
#include "SDL_PS3keyboard_c.h"
#include "SDL_PS3modes_c.h"
#include "SDL_PS3mouse_c.h"
#include "SDL_PS3_mm.h"

#include <stdlib.h> /* memalign() */

#include <cell/gcm.h>
#include <cell/sysmodule.h>
#include <sys/timer.h>

#define PS3VID_DRIVER_NAME "ps3"

#define PS3_IO_BUFFER_SIZE  (1024 * 1024) /* main memory shared with the RSX */
#define PS3_COMMAND_SIZE    0x10000       /* RSX command buffer, inside the IO buffer */
#define PS3_IO_MAP_ALIGN    (1024 * 1024) /* main memory is mapped in 1 MB pages */

/* Exported by the binary lib file but the SDK chooses to hide it... we use it anyway. */
int32_t _cellGcmInitBody(CellGcmContextData **ctx, const uint32_t cmdSize, const uint32_t ioSize, const void *ioAddress);

static int PS3_VideoInit(_THIS);
static void PS3_VideoQuit(_THIS);

static int PS3_InitGPU(SDL_DeviceData *devdata)
{
    /* Allocate a 1 MB buffer, aligned to a 1 MB boundary, to be our shared IO memory with the RSX. */
    devdata->io_buffer = memalign(PS3_IO_MAP_ALIGN, PS3_IO_BUFFER_SIZE);
    if (!devdata->io_buffer) {
        return SDL_OutOfMemory();
    }

    /* Set up the command buffer and shared IO memory */
    if (_cellGcmInitBody(&devdata->gcm_context, PS3_COMMAND_SIZE, PS3_IO_BUFFER_SIZE, devdata->io_buffer) != CELL_OK) {
        devdata->gcm_context = NULL;
        return SDL_SetError("Couldn't initialize the RSX");
    }

    /* The rest of the RSX local memory is managed by our heap */
    rsxHeapInit();
    return 0;
}

static int PS3_VideoInit(_THIS)
{
    SDL_DeviceData *devdata = (SDL_DeviceData *)_this->driverdata;

    deprintf(1, "PS3_VideoInit()");

    /* The keyboard and mouse libraries live in the IO module */
    if (cellSysmoduleIsLoaded(CELL_SYSMODULE_IO) != CELL_SYSMODULE_LOADED) {
        if (cellSysmoduleLoadModule(CELL_SYSMODULE_IO) == CELL_OK) {
            devdata->io_module_loaded = SDL_TRUE;
        }
    }

    if (PS3_InitGPU(devdata) < 0) {
        return -1;
    }
    if (PS3_InitModes(_this) < 0) {
        return -1;
    }

    /* Wait for vertical sync to flip */
    cellGcmSetFlipMode(CELL_GCM_DISPLAY_VSYNC);

    PS3_InitSysEvent(_this);

    return 0;
}

static void PS3_VideoQuit(_THIS)
{
    SDL_DeviceData *devdata = (SDL_DeviceData *)_this->driverdata;

    deprintf(1, "PS3_VideoQuit()");
    PS3_QuitSysEvent(_this);
    PS3_QuitModes(_this);

    if (devdata->io_module_loaded) {
        cellSysmoduleUnloadModule(CELL_SYSMODULE_IO);
        devdata->io_module_loaded = SDL_FALSE;
    }
    /* The RSX keeps using the IO buffer until the process exits, so it isn't freed */
}

static void PS3_WaitFlip(void)
{
    while (cellGcmGetFlipStatus() != 0) {
        sys_timer_usleep(200);
    }
    cellGcmResetFlipStatus();
}

/* Make sure the RSX is done with everything sent so far */
static void PS3_WaitIdle(SDL_DeviceData *devdata)
{
    static Uint32 ref_value = 0;
    rsxFinish(devdata->gcm_context, ++ref_value);
}

static void PS3_FreeDisplayBuffers(_THIS, SDL_WindowData *wdata)
{
    int i;

    for (i = 0; i < PS3_NUM_DISPLAY_BUFFERS; ++i) {
        if (wdata->display_buffers[i]) {
            rsxFree(wdata->display_buffers[i]);
            wdata->display_buffers[i] = NULL;
        }
    }
    wdata->display_w = wdata->display_h = 0;
}

/* Allocate the display buffers to match the current video mode */
static int PS3_UpdateDisplayBuffers(_THIS, SDL_Window *window, SDL_WindowData *wdata)
{
    SDL_DeviceData *devdata = (SDL_DeviceData *)_this->driverdata;
    SDL_VideoDisplay *display = SDL_GetDisplayForWindow(window);
    const int w = display->current_mode.w;
    const int h = display->current_mode.h;
    /* The display buffer pitch must be a multiple of 64 */
    const int pitch = (w * 4 + 63) & ~63;
    int i;

    /* The video output must read the display buffers with their pitch; a
       renderer may have changed it */
    if (PS3_SetDisplayPitch(display, (Uint32)pitch) < 0) {
        return -1;
    }

    if (wdata->display_buffers[0] && wdata->display_w == w && wdata->display_h == h) {
        return 0;
    }

    PS3_WaitIdle(devdata);
    PS3_FreeDisplayBuffers(_this, wdata);

    wdata->display_pitch = pitch;
    for (i = 0; i < PS3_NUM_DISPLAY_BUFFERS; ++i) {
        const Uint32 size = (Uint32)wdata->display_pitch * h;

        wdata->display_buffers[i] = rsxMemalign(64, size);
        if (!wdata->display_buffers[i]) {
            PS3_FreeDisplayBuffers(_this, wdata);
            return SDL_SetError("Couldn't allocate RSX memory for the display buffers");
        }
        SDL_memset(wdata->display_buffers[i], 0, size);

        if (cellGcmAddressToOffset(wdata->display_buffers[i], &wdata->display_offsets[i]) != CELL_OK ||
            cellGcmSetDisplayBuffer(i, wdata->display_offsets[i], wdata->display_pitch, w, h) != CELL_OK) {
            PS3_FreeDisplayBuffers(_this, wdata);
            return SDL_SetError("Couldn't set up the display buffers");
        }
    }
    wdata->display_w = w;
    wdata->display_h = h;
    wdata->current_buffer = 0;
    wdata->first_flip = SDL_TRUE;
    return 0;
}

static int PS3_CreateWindow(_THIS, SDL_Window *window)
{
    SDL_WindowData *wdata;

    wdata = (SDL_WindowData *)SDL_calloc(1, sizeof(SDL_WindowData));
    if (!wdata) {
        return SDL_OutOfMemory();
    }
    window->driverdata = wdata;

    /* There's only the TV: the window always has focus */
    SDL_SetMouseFocus(window);
    SDL_SetKeyboardFocus(window);
    return 0;
}

static void PS3_DestroyWindowFramebuffer(_THIS, SDL_Window *window)
{
    SDL_DeviceData *devdata = (SDL_DeviceData *)_this->driverdata;
    SDL_WindowData *wdata = (SDL_WindowData *)window->driverdata;

    if (!wdata || !wdata->fb_pixels) {
        return;
    }

    /* The RSX may still be reading the framebuffer */
    PS3_WaitIdle(devdata);
    cellGcmUnmapEaIoAddress(wdata->fb_pixels);
    free(wdata->fb_pixels);
    wdata->fb_pixels = NULL;
}

static void PS3_DestroyWindow(_THIS, SDL_Window *window)
{
    SDL_WindowData *wdata = (SDL_WindowData *)window->driverdata;

    if (wdata) {
        PS3_DestroyWindowFramebuffer(_this, window);
        PS3_WaitIdle((SDL_DeviceData *)_this->driverdata);
        PS3_FreeDisplayBuffers(_this, wdata);
        SDL_free(wdata);
        window->driverdata = NULL;
    }
}

/* A framebuffer is scaled to fit the screen, keeping its aspect ratio. The
   renderer draws the window unscaled in the middle of the screen. */
void PS3_GetWindowScreenRect(SDL_Window *window, SDL_Rect *rect)
{
    const SDL_WindowData *wdata = (const SDL_WindowData *)window->driverdata;
    const SDL_VideoDisplay *display = SDL_GetDisplayForWindow(window);
    const int screen_w = display ? display->current_mode.w : 0;
    const int screen_h = display ? display->current_mode.h : 0;
    int w, h;

    if (wdata && wdata->fb_pixels) {
        w = wdata->fb_w;
        h = wdata->fb_h;
        if (w * screen_h > h * screen_w) {
            rect->w = screen_w;
            rect->h = (h * screen_w) / w;
        } else {
            rect->h = screen_h;
            rect->w = (w * screen_h) / h;
        }
    } else {
        SDL_GetWindowSizeInPixels(window, &w, &h);
        rect->w = w;
        rect->h = h;
    }
    rect->x = SDL_max((screen_w - rect->w) / 2, 0);
    rect->y = SDL_max((screen_h - rect->h) / 2, 0);
}

static int PS3_CreateWindowFramebuffer(_THIS, SDL_Window *window, Uint32 *format, void **pixels, int *pitch)
{
    SDL_WindowData *wdata = (SDL_WindowData *)window->driverdata;
    int w, h;

    PS3_DestroyWindowFramebuffer(_this, window);

    if (PS3_UpdateDisplayBuffers(_this, window, wdata) < 0) {
        return -1;
    }

    SDL_GetWindowSizeInPixels(window, &w, &h);
    if (w <= 0 || h <= 0 || w > 2047 || h > 2047) {
        return SDL_SetError("Unsupported window size %dx%d", w, h);
    }

    /* The RSX needs a 64 byte aligned pitch, and maps main memory in 1 MB pages */
    wdata->fb_w = w;
    wdata->fb_h = h;
    wdata->fb_pitch = (w * 4 + 63) & ~63;
    wdata->fb_size = ((Uint32)wdata->fb_pitch * h + PS3_IO_MAP_ALIGN - 1) & ~(PS3_IO_MAP_ALIGN - 1);
    wdata->fb_pixels = memalign(PS3_IO_MAP_ALIGN, wdata->fb_size);
    if (!wdata->fb_pixels) {
        return SDL_OutOfMemory();
    }
    SDL_memset(wdata->fb_pixels, 0, wdata->fb_size);

    if (cellGcmMapMainMemory(wdata->fb_pixels, wdata->fb_size, &wdata->fb_offset) != CELL_OK) {
        free(wdata->fb_pixels);
        wdata->fb_pixels = NULL;
        return SDL_SetError("Couldn't map the framebuffer for the RSX");
    }

    *format = SDL_PIXELFORMAT_ARGB8888;
    *pixels = wdata->fb_pixels;
    *pitch = wdata->fb_pitch;

    /* The window's contents moved on the screen */
    PS3_RefreshCursor();
    return 0;
}

static int PS3_UpdateWindowFramebuffer(_THIS, SDL_Window *window, const SDL_Rect *rects, int numrects)
{
    SDL_DeviceData *devdata = (SDL_DeviceData *)_this->driverdata;
    SDL_WindowData *wdata = (SDL_WindowData *)window->driverdata;
    CellGcmContextData *context = devdata->gcm_context;
    CellGcmTransferScale scale;
    CellGcmTransferSurface surface;
    SDL_Rect out;
    int out_x, out_y, out_w, out_h;

    if (!wdata || !wdata->fb_pixels) {
        return SDL_SetError("No framebuffer");
    }

    PS3_GetWindowScreenRect(window, &out);
    out_x = out.x;
    out_y = out.y;
    out_w = out.w;
    out_h = out.h;

    SDL_zero(scale);
    scale.conversion = CELL_GCM_TRANSFER_CONVERSION_TRUNCATE;
    scale.format = CELL_GCM_TRANSFER_SCALE_FORMAT_A8R8G8B8;
    scale.operation = CELL_GCM_TRANSFER_OPERATION_SRCCOPY;
    scale.clipX = out_x;
    scale.clipY = out_y;
    scale.clipW = out_w;
    scale.clipH = out_h;
    scale.outX = out_x;
    scale.outY = out_y;
    scale.outW = out_w;
    scale.outH = out_h;
    scale.ratioX = (wdata->fb_w << 20) / out_w;
    scale.ratioY = (wdata->fb_h << 20) / out_h;
    scale.inX = 0;
    scale.inY = 0;
    scale.inW = wdata->fb_w;
    scale.inH = wdata->fb_h;
    scale.offset = wdata->fb_offset;
    scale.pitch = wdata->fb_pitch;
    scale.origin = CELL_GCM_TRANSFER_ORIGIN_CORNER;
    scale.interp = CELL_GCM_TRANSFER_INTERPOLATOR_ZOH;

    SDL_zero(surface);
    surface.format = CELL_GCM_TRANSFER_SURFACE_FORMAT_A8R8G8B8;
    surface.pitch = wdata->display_pitch;
    surface.offset = wdata->display_offsets[wdata->current_buffer];

    if (wdata->first_flip) {
        cellGcmResetFlipStatus();
    }

    /* Copy the framebuffer into the back buffer, then flip to it */
    cellGcmSetTransferScaleMode(context, CELL_GCM_TRANSFER_MAIN_TO_LOCAL, CELL_GCM_TRANSFER_SURFACE);
    cellGcmSetTransferScaleSurface(context, &scale, &surface);
    cellGcmSetFlip(context, wdata->current_buffer);
    rsxFlushBuffer(context);
    cellGcmSetWaitFlip(context);

    /* Wait until the flip happened, which also means the RSX is done reading the
       framebuffer and the application can draw the next frame into it. */
    PS3_WaitFlip();

    wdata->first_flip = SDL_FALSE;
    wdata->current_buffer = (wdata->current_buffer + 1) % PS3_NUM_DISPLAY_BUFFERS;
    return 0;
}

static void PS3_DeleteDevice(SDL_VideoDevice *device)
{
    SDL_free(device->driverdata);
    SDL_free(device);
}

static SDL_VideoDevice *PS3_CreateDevice(void)
{
    SDL_VideoDevice *device;
    SDL_DeviceData *devdata;

    device = (SDL_VideoDevice *)SDL_calloc(1, sizeof(SDL_VideoDevice));
    if (!device) {
        SDL_OutOfMemory();
        return NULL;
    }
    devdata = (SDL_DeviceData *)SDL_calloc(1, sizeof(SDL_DeviceData));
    if (!devdata) {
        SDL_free(device);
        SDL_OutOfMemory();
        return NULL;
    }
    device->driverdata = devdata;

    /* Set the function pointers */
    device->VideoInit = PS3_VideoInit;
    device->VideoQuit = PS3_VideoQuit;
    device->GetDisplayModes = PS3_GetDisplayModes;
    device->SetDisplayMode = PS3_SetDisplayMode;
    device->CreateSDLWindow = PS3_CreateWindow;
    device->DestroyWindow = PS3_DestroyWindow;
    device->CreateWindowFramebuffer = PS3_CreateWindowFramebuffer;
    device->UpdateWindowFramebuffer = PS3_UpdateWindowFramebuffer;
    device->DestroyWindowFramebuffer = PS3_DestroyWindowFramebuffer;
    device->PumpEvents = PS3_PumpEvents;
    device->HasScreenKeyboardSupport = PS3_HasScreenKeyboardSupport;
    device->ShowScreenKeyboard = PS3_ShowScreenKeyboard;
    device->HideScreenKeyboard = PS3_HideScreenKeyboard;
    device->IsScreenKeyboardShown = PS3_IsScreenKeyboardShown;

    device->free = PS3_DeleteDevice;

    return device;
}

VideoBootStrap PS3_bootstrap = {
    PS3VID_DRIVER_NAME, "SDL PS3 video driver",
    PS3_CreateDevice,
    NULL /* no ShowMessageBox implementation */
};

#endif /* SDL_VIDEO_DRIVER_PS3 */

/* vi: set ts=4 sw=4 expandtab: */
