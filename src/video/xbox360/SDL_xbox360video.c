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

#ifdef SDL_VIDEO_DRIVER_XBOX360

/* Xbox 360 video driver.

   The console has a single fullscreen "window". Drawing goes through the
   Xbox 360 render driver (src/render/xbox360), which owns the Direct3D
   device. This driver doesn't implement the window framebuffer functions, so
   SDL_GetWindowSurface()/SDL_UpdateWindowSurface() automatically use a
   streaming texture on that renderer instead. */

#include "SDL_video.h"
#include "SDL_mouse.h"
#include "../SDL_sysvideo.h"
#include "../SDL_pixels_c.h"
#include "../../events/SDL_events_c.h"

#include "SDL_xbox360video.h"
#include "SDL_xbox360events_c.h"
#include "SDL_xbox360messagebox.h"

static void XBOX360_GetBackBufferSize(int *w, int *h, float *refresh_rate)
{
    XVIDEO_MODE mode;

    SDL_zero(mode);
    XGetVideoMode(&mode);

    /* The hardware scaler takes care of the actual output resolution, so use
       the usual title resolutions: 1280x720 for HD widescreen (this also
       fits in EDRAM without tiling, unlike 1080p), and a matching size for
       4:3 and standard definition displays. */
    if (mode.fIsHiDef) {
        if (mode.fIsWideScreen) {
            *w = 1280;
            *h = 720;
        } else {
            *w = 1024;
            *h = 768;
        }
    } else {
        *w = mode.fIsWideScreen ? 848 : 640;
        *h = 480;
    }
    *refresh_rate = mode.RefreshRate;
}

static int XBOX360_VideoInit(_THIS)
{
    SDL_VideoData *data = (SDL_VideoData *)_this->driverdata;
    SDL_DisplayMode mode;
    float refresh_rate = 0.0f;

    SDL_zero(mode);
    XBOX360_GetBackBufferSize(&mode.w, &mode.h, &refresh_rate);
    mode.format = SDL_PIXELFORMAT_RGB888;
    mode.refresh_rate = (int)(refresh_rate + 0.5f);
    mode.driverdata = NULL;

    if (SDL_AddBasicVideoDisplay(&mode) < 0) {
        return -1;
    }

    SDL_AddDisplayMode(&_this->displays[0], &mode);

    /* Listen for the guide button UI so focus changes can be reported */
    data->notify_listener = XNotifyCreateListener(XNOTIFY_SYSTEM);

    XBOX360_InitKeyboard(_this);

    return 0;
}

static void XBOX360_VideoQuit(_THIS)
{
    SDL_VideoData *data = (SDL_VideoData *)_this->driverdata;

    if (data->notify_listener) {
        CloseHandle(data->notify_listener);
        data->notify_listener = NULL;
    }
}

static int XBOX360_SetDisplayMode(_THIS, SDL_VideoDisplay *display, SDL_DisplayMode *mode)
{
    /* There's only one mode */
    return 0;
}

static int XBOX360_CreateWindow(_THIS, SDL_Window *window)
{
    SDL_VideoDisplay *display = SDL_GetDisplayForWindow(window);

    if (_this->windows && _this->windows != window) {
        return SDL_SetError("The Xbox 360 only supports one window");
    }

    /* The window always covers the whole screen */
    window->x = 0;
    window->y = 0;
    window->w = display->desktop_mode.w;
    window->h = display->desktop_mode.h;

    window->flags &= ~(SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN);
    window->flags |= SDL_WINDOW_SHOWN | SDL_WINDOW_FULLSCREEN | SDL_WINDOW_BORDERLESS | SDL_WINDOW_INPUT_FOCUS;

    /* One window, it always has focus */
    SDL_SetMouseFocus(window);
    SDL_SetKeyboardFocus(window);

    return 0;
}

static int XBOX360_CreateWindowFrom(_THIS, SDL_Window *window, const void *data)
{
    return SDL_Unsupported();
}

static void XBOX360_DestroyWindow(_THIS, SDL_Window *window)
{
}

static void XBOX360_DeleteDevice(SDL_VideoDevice *device)
{
    SDL_free(device->driverdata);
    SDL_free(device);
}

static SDL_VideoDevice *XBOX360_CreateDevice(void)
{
    SDL_VideoDevice *device;
    SDL_VideoData *data;

    /* Initialize all variables that we clean on shutdown */
    device = (SDL_VideoDevice *)SDL_calloc(1, sizeof(SDL_VideoDevice));
    if (!device) {
        SDL_OutOfMemory();
        return NULL;
    }
    data = (SDL_VideoData *)SDL_calloc(1, sizeof(SDL_VideoData));
    if (!data) {
        SDL_free(device);
        SDL_OutOfMemory();
        return NULL;
    }
    device->driverdata = data;

    /* Set the function pointers */
    device->VideoInit = XBOX360_VideoInit;
    device->VideoQuit = XBOX360_VideoQuit;
    device->SetDisplayMode = XBOX360_SetDisplayMode;
    device->CreateSDLWindow = XBOX360_CreateWindow;
    device->CreateSDLWindowFrom = XBOX360_CreateWindowFrom;
    device->DestroyWindow = XBOX360_DestroyWindow;
    device->PumpEvents = XBOX360_PumpEvents;
    device->StartTextInput = XBOX360_StartTextInput;
    device->StopTextInput = XBOX360_StopTextInput;
    device->HasScreenKeyboardSupport = XBOX360_HasScreenKeyboardSupport;
    device->ShowScreenKeyboard = XBOX360_ShowScreenKeyboard;
    device->HideScreenKeyboard = XBOX360_HideScreenKeyboard;
    device->IsScreenKeyboardShown = XBOX360_IsScreenKeyboardShown;

    device->free = XBOX360_DeleteDevice;

    return device;
}

VideoBootStrap XBOX360_bootstrap = {
    XBOX360VID_DRIVER_NAME, "Xbox 360 video driver",
    XBOX360_CreateDevice,
    XBOX360_ShowMessageBox
};

#endif /* SDL_VIDEO_DRIVER_XBOX360 */

/* vi: set ts=4 sw=4 expandtab: */
