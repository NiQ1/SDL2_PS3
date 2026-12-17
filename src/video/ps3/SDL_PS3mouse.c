/*
    SDL - Simple DirectMedia Layer
    Copyright (C) 1997-2010 Sam Lantinga

    This library is free software; you can redistribute it and/or
    modify it under the terms of the GNU Lesser General Public
    License as published by the Free Software Foundation; either
    version 2.1 of the License, or (at your option) any later version.

    This library is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
    Lesser General Public License for more details.

    You should have received a copy of the GNU Lesser General Public
    License along with this library; if not, write to the Free Software
    Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA

    Sam Lantinga
    slouken@libsdl.org
*/
#include "../../SDL_internal.h"

#ifdef SDL_VIDEO_DRIVER_PS3

#include "SDL_events.h"
#include "../../events/SDL_mouse_c.h"

#include <cell/mouse.h>

#include "SDL_PS3video.h"
#include "SDL_PS3mouse_c.h"

static void checkMouseConnected(_THIS) {
    SDL_DeviceData *data =
        (SDL_DeviceData *) _this->driverdata;

    CellMouseInfo mouseinfo;
    cellMouseGetInfo(&mouseinfo);

    if (mouseinfo.status[0] == 1 && !data->mouse_connected) // Connected
    {
        data->mouse_connected = SDL_TRUE;
        data->mouse_buttons = 0;

        // Old events in the queue are discarded
        cellMouseClearBuf(0);
    }
    else if (mouseinfo.status[0] != 1 && data->mouse_connected) // Disconnected
    {
        data->mouse_connected = SDL_FALSE;
        data->mouse_buttons = 0;
    }
}

static void updateMouseButtons(_THIS, const CellMouseData *mouse) {
    SDL_DeviceData *data =
        (SDL_DeviceData *) _this->driverdata;
    // There should only be one window
    SDL_Window *window = _this->windows;

    // Check left mouse button changes
    SDL_bool oldLMB = (data->mouse_buttons & 1) ? SDL_TRUE : SDL_FALSE;
    SDL_bool newLMB = (mouse->buttons & 1) ? SDL_TRUE : SDL_FALSE;
    if (newLMB != oldLMB) {
        SDL_SendMouseButton(window, 0, newLMB ? SDL_PRESSED : SDL_RELEASED, SDL_BUTTON_LEFT);
    }

    // Check rigth mouse button changes
    SDL_bool oldRMB = (data->mouse_buttons & 2) ? SDL_TRUE : SDL_FALSE;
    SDL_bool newRMB = (mouse->buttons & 2) ? SDL_TRUE : SDL_FALSE;
    if (newRMB != oldRMB) {
        SDL_SendMouseButton(window, 0, newRMB ? SDL_PRESSED : SDL_RELEASED, SDL_BUTTON_RIGHT);
    }

    // Check middle mouse button changes
    SDL_bool oldMMB = (data->mouse_buttons & 4) ? SDL_TRUE : SDL_FALSE;
    SDL_bool newMMB = (mouse->buttons & 4) ? SDL_TRUE : SDL_FALSE;
    if (newMMB != oldMMB) {
        SDL_SendMouseButton(window, 0, newMMB ? SDL_PRESSED : SDL_RELEASED, SDL_BUTTON_MIDDLE);
    }

    data->mouse_buttons = mouse->buttons;
}

static void updateMousePosition(_THIS, const CellMouseData *mouse) {
    // There should only be one window
    SDL_Window *window = _this->windows;

    // Mouse movement is relative
    if (mouse->x_axis || mouse->y_axis) {
        SDL_SendMouseMotion(window, 0, 1, mouse->x_axis, mouse->y_axis);
    }
}

static void updateMouseWheel(_THIS, const CellMouseData *mouse) {
    // There should only be one window
    SDL_Window *window = _this->windows;

    if (mouse->tilt || mouse->wheel) {
        SDL_SendMouseWheel(window, 0, (float)mouse->tilt, (float)mouse->wheel, SDL_MOUSEWHEEL_NORMAL);
    }
}

void
PS3_PumpMouse(_THIS)
{
    SDL_DeviceData *data =
        (SDL_DeviceData *) _this->driverdata;

    // Check if a mouse has been connected / disconnected
    checkMouseConnected(_this);

    if (data->mouse_connected)
    {
        CellMouseDataList datalist;
        Uint32 i;

        if (cellMouseGetDataList(0, &datalist) != CELL_OK) {
            return;
        }
        for (i = 0; i < datalist.list_num; i++) {
            // Send SDL events
            updateMouseButtons(_this, &datalist.list[i]);
            updateMousePosition(_this, &datalist.list[i]);
            updateMouseWheel(_this, &datalist.list[i]);
        }
    }
}

/* The mouse only reports movement, so relative mode is what it does anyway:
   SDL stops keeping the position in the window and reports the movement */
static int PS3_SetRelativeMouseMode(SDL_bool enabled)
{
    (void)enabled;
    return 0;
}

/* There's no pointer of the system's to move, so SDL's position is moved */
static void PS3_WarpMouse(SDL_Window *window, int x, int y)
{
    SDL_SendMouseMotion(window, 0, 0, x, y);
}

void
PS3_InitMouse(_THIS)
{
    SDL_DeviceData *data =
        (SDL_DeviceData *) _this->driverdata;
    SDL_Mouse *mouse = SDL_GetMouse();

    mouse->SetRelativeMouseMode = PS3_SetRelativeMouseMode;
    mouse->WarpMouse = PS3_WarpMouse;

    // Support only one mouse for now
    cellMouseInit(1);

    data->mouse_connected = SDL_FALSE;
}

void
PS3_QuitMouse(_THIS)
{
    cellMouseEnd();
}

#endif /* SDL_VIDEO_DRIVER_PS3 */

/* vi: set ts=4 sw=4 expandtab: */
