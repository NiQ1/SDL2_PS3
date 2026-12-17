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

#include "../../events/SDL_events_c.h"
#include "../../events/SDL_keyboard_c.h"

#include "SDL_PS3video.h"
#include "SDL_PS3events_c.h"
#include "SDL_PS3keyboard_c.h"
#include "SDL_PS3mouse_c.h"

#include <sysutil/sysutil_common.h>
#include <sysutil/sysutil_oskdialog.h>

/* The system utility callback slot SDL uses */
#define PS3_SYSUTIL_CALLBACK_SLOT 0

static void PS3_SysutilCallback(uint64_t status, uint64_t param, void *userdata)
{
    SDL_Window *window = SDL_GetKeyboardFocus();

    switch (status) {
    case CELL_SYSUTIL_REQUEST_EXITGAME:
        deprintf(1, "Quit game requested");
        SDL_SendQuit();
        break;
    case CELL_SYSUTIL_SYSTEM_MENU_OPEN:
        /* The XMB is open on top of the game */
        if (window) {
            SDL_SendWindowEvent(window, SDL_WINDOWEVENT_FOCUS_LOST, 0, 0);
        }
        break;
    case CELL_SYSUTIL_SYSTEM_MENU_CLOSE:
        if (window) {
            SDL_SendWindowEvent(window, SDL_WINDOWEVENT_FOCUS_GAINED, 0, 0);
        }
        break;
    case CELL_SYSUTIL_OSKDIALOG_LOADED:
    case CELL_SYSUTIL_OSKDIALOG_FINISHED:
    case CELL_SYSUTIL_OSKDIALOG_UNLOADED:
        PS3_ScreenKeyboardEvent((SDL_VideoDevice *)userdata, status);
        break;
    default:
        break;
    }
}

void PS3_PumpEvents(_THIS)
{
    cellSysutilCheckCallback();
    PS3_PumpKeyboard(_this);
    PS3_PumpMouse(_this);
}

void PS3_InitSysEvent(_THIS)
{
    cellSysutilRegisterCallback(PS3_SYSUTIL_CALLBACK_SLOT, PS3_SysutilCallback, _this);
    PS3_InitKeyboard(_this);
    PS3_InitMouse(_this);
}

void PS3_QuitSysEvent(_THIS)
{
    /* The dialog's closing is reported through the callback */
    PS3_QuitScreenKeyboard(_this);
    cellSysutilUnregisterCallback(PS3_SYSUTIL_CALLBACK_SLOT);
    PS3_QuitKeyboard(_this);
    PS3_QuitMouse(_this);
}

#endif /* SDL_VIDEO_DRIVER_PS3 */

/* vi: set ts=4 sw=4 expandtab: */
