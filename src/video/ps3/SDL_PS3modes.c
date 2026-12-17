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

#include "SDL_timer.h"
#include "../SDL_sysvideo.h"
#include "SDL_PS3video.h"
#include "SDL_PS3modes_c.h"
#include "SDL_PS3mouse_c.h"

#include <sysutil/sysutil_sysparam.h>

/* cellVideoOutGetState() reports this state while the video output is being reconfigured */
#define PS3_VIDEO_OUT_STATE_BUSY 3

static int PS3_WaitVideoOutReady(void)
{
    CellVideoOutState state;

    do {
        SDL_Delay(10);
        if (cellVideoOutGetState(CELL_VIDEO_OUT_PRIMARY, 0, &state) != CELL_OK) {
            return SDL_SetError("cellVideoOutGetState() failed");
        }
    } while (state.state == PS3_VIDEO_OUT_STATE_BUSY);

    return 0;
}

int PS3_InitModes(_THIS)
{
    SDL_DisplayMode mode;
    PS3_DisplayModeData *modedata;
    CellVideoOutState state;
    CellVideoOutResolution res;

    deprintf(1, "+PS3_InitModes()");

    /* Get the state of the display, which must be enabled */
    if (cellVideoOutGetState(CELL_VIDEO_OUT_PRIMARY, 0, &state) != CELL_OK) {
        return SDL_SetError("cellVideoOutGetState() failed");
    }
    if (state.state != CELL_VIDEO_OUT_OUTPUT_STATE_ENABLED) {
        return SDL_SetError("The video output is disabled");
    }

    /* Get the current resolution */
    if (cellVideoOutGetResolution(state.displayMode.resolutionId, &res) != CELL_OK) {
        return SDL_SetError("cellVideoOutGetResolution() failed");
    }

    modedata = (PS3_DisplayModeData *)SDL_calloc(1, sizeof(*modedata));
    if (!modedata) {
        return SDL_OutOfMemory();
    }
    modedata->vconfig.resolutionId = state.displayMode.resolutionId;
    modedata->vconfig.format = CELL_VIDEO_OUT_BUFFER_COLOR_FORMAT_X8R8G8B8;
    modedata->vconfig.aspect = state.displayMode.aspect;
    modedata->vconfig.pitch = res.width * 4;

    /* Set up the display in its current mode */
    if (cellVideoOutConfigure(CELL_VIDEO_OUT_PRIMARY, &modedata->vconfig, NULL, 1) != CELL_OK) {
        SDL_free(modedata);
        return SDL_SetError("cellVideoOutConfigure() failed");
    }
    if (PS3_WaitVideoOutReady() < 0) {
        SDL_free(modedata);
        return -1;
    }

    SDL_zero(mode);
    mode.format = SDL_PIXELFORMAT_ARGB8888;
    mode.w = res.width;
    mode.h = res.height;
    mode.refresh_rate = 0;
    mode.driverdata = modedata;
    if (SDL_AddBasicVideoDisplay(&mode) < 0) {
        SDL_free(modedata);
        return -1;
    }

    deprintf(1, "-PS3_InitModes()");
    return 0;
}

/* Display modes available on the PS3 */
static const struct
{
    int w, h;
    CellVideoOutResolutionId resolution;
} ps3_modes[] = {
    { 1920, 1080, CELL_VIDEO_OUT_RESOLUTION_1080 },
    { 1280, 720, CELL_VIDEO_OUT_RESOLUTION_720 },
    { 720, 576, CELL_VIDEO_OUT_RESOLUTION_576 },
    { 720, 480, CELL_VIDEO_OUT_RESOLUTION_480 },
};

void PS3_GetDisplayModes(_THIS, SDL_VideoDisplay *display)
{
    int i;

    for (i = 0; i < SDL_arraysize(ps3_modes); ++i) {
        SDL_DisplayMode mode;
        PS3_DisplayModeData *modedata;

        /* Only offer the modes the TV supports */
        if (!cellVideoOutGetResolutionAvailability(CELL_VIDEO_OUT_PRIMARY, ps3_modes[i].resolution,
                                                   CELL_VIDEO_OUT_ASPECT_AUTO, 0)) {
            continue;
        }

        modedata = (PS3_DisplayModeData *)SDL_calloc(1, sizeof(*modedata));
        if (!modedata) {
            return;
        }
        modedata->vconfig.resolutionId = ps3_modes[i].resolution;
        modedata->vconfig.format = CELL_VIDEO_OUT_BUFFER_COLOR_FORMAT_X8R8G8B8;
        modedata->vconfig.aspect = CELL_VIDEO_OUT_ASPECT_AUTO;
        modedata->vconfig.pitch = ps3_modes[i].w * 4;

        SDL_zero(mode);
        mode.format = SDL_PIXELFORMAT_ARGB8888;
        mode.w = ps3_modes[i].w;
        mode.h = ps3_modes[i].h;
        mode.refresh_rate = 0;
        mode.driverdata = modedata;

        /* SDL owns (and frees) the driver data of the modes it accepts */
        if (!SDL_AddDisplayMode(display, &mode)) {
            SDL_free(modedata);
        }
    }
}

/* The cursor must be hidden while the video output changes */
static int PS3_ConfigureVideoOut(CellVideoOutConfiguration *vconfig)
{
    int result;

    PS3_SuspendCursor();
    if (cellVideoOutConfigure(CELL_VIDEO_OUT_PRIMARY, vconfig, NULL, 0) != CELL_OK) {
        result = -1;
    } else {
        result = PS3_WaitVideoOutReady();
    }
    PS3_ResumeCursor();
    return result;
}

int PS3_SetDisplayMode(_THIS, SDL_VideoDisplay *display, SDL_DisplayMode *mode)
{
    PS3_DisplayModeData *modedata = (PS3_DisplayModeData *)mode->driverdata;

    deprintf(2, "Setting video out resolution %u", (unsigned int)modedata->vconfig.resolutionId);
    if (PS3_ConfigureVideoOut(&modedata->vconfig) < 0) {
        return SDL_SetError("Couldn't set the video mode");
    }
    return 0;
}

/* The pitch the video output reads the display buffers with, which must
   match theirs. Tiled display buffers have a larger pitch than the mode's
   width needs. */
int PS3_SetDisplayPitch(SDL_VideoDisplay *display, Uint32 pitch)
{
    PS3_DisplayModeData *modedata = (PS3_DisplayModeData *)display->current_mode.driverdata;

    if (!modedata) {
        return SDL_SetError("No video mode set");
    }
    if (modedata->vconfig.pitch == pitch) {
        return 0;
    }
    modedata->vconfig.pitch = pitch;
    if (PS3_ConfigureVideoOut(&modedata->vconfig) < 0) {
        return SDL_SetError("Couldn't set the display pitch");
    }
    return 0;
}

void PS3_QuitModes(_THIS)
{
}

#endif /* SDL_VIDEO_DRIVER_PS3 */

/* vi: set ts=4 sw=4 expandtab: */
