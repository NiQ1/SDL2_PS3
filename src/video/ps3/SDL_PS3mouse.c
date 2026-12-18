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
#include "SDL_timer.h"
#include "../../events/SDL_mouse_c.h"
#include "../../events/default_cursor.h"

#include <cell/gcm.h>
#include <cell/mouse.h>
#include <sysutil/sysutil_sysparam.h>

#include "SDL_PS3video.h"
#include "SDL_PS3mouse_c.h"
#include "SDL_PS3_mm.h"

/* The cursor is the RSX's: a 64x64 ARGB image in local memory that the video
   output puts over the display, wherever it's told to. Its top left corner
   can't be off the screen, or on its top line, so a cursor whose hot spot
   isn't there is copied, moved within the image, when it gets close to the
   top or left edge. */
#define PS3_CURSOR_SIZE  64
#define PS3_CURSOR_BYTES (PS3_CURSOR_SIZE * PS3_CURSOR_SIZE * 4)

typedef struct PS3_CursorData
{
    Uint32 *image; /* in RSX local memory */
    Uint32 offset;
    Uint32 *pixels; /* a copy in main memory, to move it from */
    int hot_x;
    int hot_y;
    SDL_bool shown; /* the video output has read the image */
} PS3_CursorData;

static struct
{
    SDL_bool initialized;   /* cellGcmInitCursor() was called */
    SDL_bool enabled;       /* the RSX shows the cursor */
    SDL_bool suspended;     /* the video output is being reconfigured */
    SDL_Cursor *cursor;     /* what SDL wants shown, if anything */
    Uint32 *moved[2];       /* moved copies of the cursor, for the edges */
    Uint32 moved_offsets[2];
    int moved_index;
    int moved_x;            /* how far the last copy was moved */
    int moved_y;
    SDL_Cursor *moved_cursor;
} ps3_cursor;

static SDL_bool PS3_IsMouseConnected(void)
{
    SDL_VideoDevice *device = SDL_GetVideoDevice();

    return (device && ((SDL_DeviceData *)device->driverdata)->mouse_connected) ? SDL_TRUE : SDL_FALSE;
}

static void PS3_SetCursorEnabled(SDL_bool enabled)
{
    if (enabled == ps3_cursor.enabled) {
        return;
    }
    if (enabled) {
        cellGcmSetCursorEnable();
    } else {
        cellGcmSetCursorDisable();
    }
    ps3_cursor.enabled = enabled;
}

/* A copy of the cursor moved left by dx and up by dy, which isn't changed
   while it's shown */
static Uint32 PS3_GetMovedCursor(SDL_Cursor *cursor, int dx, int dy)
{
    const PS3_CursorData *curdata = (const PS3_CursorData *)cursor->driverdata;
    Uint32 *image;
    int y;

    if (cursor == ps3_cursor.moved_cursor && dx == ps3_cursor.moved_x && dy == ps3_cursor.moved_y) {
        return ps3_cursor.moved_offsets[ps3_cursor.moved_index];
    }
    if (!ps3_cursor.moved[0] || !ps3_cursor.moved[1]) {
        int i;

        for (i = 0; i < 2; ++i) {
            if (!ps3_cursor.moved[i]) {
                ps3_cursor.moved[i] = (Uint32 *)rsxMemalign(CELL_GCM_CURSOR_ALIGN_OFFSET, PS3_CURSOR_BYTES);
            }
            if (!ps3_cursor.moved[i] ||
                cellGcmAddressToOffset(ps3_cursor.moved[i], &ps3_cursor.moved_offsets[i]) != CELL_OK) {
                /* Show it unmoved, as close as it can be */
                return curdata->offset;
            }
        }
    }

    ps3_cursor.moved_index = !ps3_cursor.moved_index;
    image = ps3_cursor.moved[ps3_cursor.moved_index];
    for (y = 0; y < PS3_CURSOR_SIZE; ++y) {
        Uint32 *row = image + y * PS3_CURSOR_SIZE;

        if (y + dy < PS3_CURSOR_SIZE) {
            const Uint32 *src = curdata->pixels + (y + dy) * PS3_CURSOR_SIZE + dx;
            SDL_memcpy(row, src, (PS3_CURSOR_SIZE - dx) * 4);
            SDL_memset(row + PS3_CURSOR_SIZE - dx, 0, dx * 4);
        } else {
            SDL_memset(row, 0, PS3_CURSOR_SIZE * 4);
        }
    }
    ps3_cursor.moved_cursor = cursor;
    ps3_cursor.moved_x = dx;
    ps3_cursor.moved_y = dy;
    return ps3_cursor.moved_offsets[ps3_cursor.moved_index];
}

/* Show the cursor SDL wants where the mouse is, or hide it */
static void PS3_UpdateCursor(void)
{
    SDL_Mouse *mouse = SDL_GetMouse();
    SDL_Cursor *cursor = ps3_cursor.cursor;

    if (!ps3_cursor.initialized) {
        return;
    }

    /* There's no cursor without a mouse, so games played with a controller
       don't get one */
    if (cursor && !ps3_cursor.suspended && PS3_IsMouseConnected() && mouse->focus) {
        PS3_CursorData *curdata = (PS3_CursorData *)cursor->driverdata;
        const SDL_VideoDisplay *display = SDL_GetDisplayForWindow(mouse->focus);
        SDL_Rect rect;
        int w, h, x, y, dx = 0, dy = 0;
        Uint32 offset = curdata->offset;

        SDL_GetWindowSize(mouse->focus, &w, &h);
        PS3_GetWindowScreenRect(mouse->focus, &rect);
        x = rect.x + (w > 0 ? (mouse->x * rect.w) / w : 0) - curdata->hot_x;
        y = rect.y + (h > 0 ? (mouse->y * rect.h) / h : 0) - curdata->hot_y;
        if (x < 0) {
            dx = SDL_min(-x, PS3_CURSOR_SIZE - 1);
            x = 0;
        }
        /* The video output can't put it on the top line */
        if (y < 1) {
            dy = SDL_min(1 - y, PS3_CURSOR_SIZE - 1);
            y = 1;
        }
        if (dx || dy) {
            offset = PS3_GetMovedCursor(cursor, dx, dy);
        }
        if (display) {
            x = SDL_min(x, display->current_mode.w - 1);
            y = SDL_min(y, display->current_mode.h - 1);
        }

        curdata->shown = SDL_TRUE;
        cellGcmSetCursorImageOffset(offset);
        cellGcmSetCursorPosition(x, y);
        PS3_SetCursorEnabled(SDL_TRUE);
    } else {
        PS3_SetCursorEnabled(SDL_FALSE);
    }
    cellGcmUpdateCursor();
}

static SDL_Cursor *PS3_CreateCursor(SDL_Surface *surface, int hot_x, int hot_y)
{
    SDL_Cursor *cursor;
    PS3_CursorData *curdata;
    SDL_Surface *converted;
    Uint8 levels[256];
    uint8_t range = CELL_VIDEO_OUT_RGB_OUTPUT_RANGE_FULL;
    int x, y, w, h;

    cursor = (SDL_Cursor *)SDL_calloc(1, sizeof(*cursor));
    curdata = (PS3_CursorData *)SDL_calloc(1, sizeof(*curdata));
    if (!cursor || !curdata) {
        SDL_free(cursor);
        SDL_free(curdata);
        SDL_OutOfMemory();
        return NULL;
    }
    cursor->driverdata = curdata;

    curdata->pixels = (Uint32 *)SDL_calloc(1, PS3_CURSOR_BYTES);
    curdata->image = (Uint32 *)rsxMemalign(CELL_GCM_CURSOR_ALIGN_OFFSET, PS3_CURSOR_BYTES);
    if (!curdata->pixels || !curdata->image ||
        cellGcmAddressToOffset(curdata->image, &curdata->offset) != CELL_OK) {
        SDL_SetError("Couldn't allocate RSX memory for the cursor");
        goto failed;
    }

    /* ARGB8888 is the cursor's format on a big endian CPU */
    converted = SDL_ConvertSurfaceFormat(surface, SDL_PIXELFORMAT_ARGB8888, 0);
    if (!converted) {
        goto failed;
    }

    /* The video output doesn't convert the cursor to the TV's range of levels,
       as it does the display buffers */
    cellVideoOutGetConvertCursorColorInfo(&range);
    for (x = 0; x < 256; ++x) {
        levels[x] = (range == CELL_VIDEO_OUT_RGB_OUTPUT_RANGE_LIMITED) ? (Uint8)(16 + (x * 219 + 127) / 255) : (Uint8)x;
    }

    /* A larger cursor is cut */
    w = SDL_min(converted->w, PS3_CURSOR_SIZE);
    h = SDL_min(converted->h, PS3_CURSOR_SIZE);
    for (y = 0; y < h; ++y) {
        const Uint32 *src = (const Uint32 *)((const Uint8 *)converted->pixels + y * converted->pitch);
        Uint32 *dst = curdata->pixels + y * PS3_CURSOR_SIZE;

        for (x = 0; x < w; ++x) {
            const Uint32 pixel = src[x];
            dst[x] = (pixel & 0xFF000000) |
                     ((Uint32)levels[(pixel >> 16) & 0xFF] << 16) |
                     ((Uint32)levels[(pixel >> 8) & 0xFF] << 8) |
                     levels[pixel & 0xFF];
        }
    }
    SDL_FreeSurface(converted);
    SDL_memcpy(curdata->image, curdata->pixels, PS3_CURSOR_BYTES);

    curdata->hot_x = SDL_clamp(hot_x, 0, PS3_CURSOR_SIZE - 1);
    curdata->hot_y = SDL_clamp(hot_y, 0, PS3_CURSOR_SIZE - 1);
    return cursor;

failed:
    if (curdata->image) {
        rsxFree(curdata->image);
    }
    SDL_free(curdata->pixels);
    SDL_free(curdata);
    SDL_free(cursor);
    return NULL;
}

static int PS3_ShowCursor(SDL_Cursor *cursor)
{
    if (!ps3_cursor.initialized) {
        if (cellGcmInitCursor() != CELL_OK) {
            return SDL_SetError("Couldn't initialize the cursor");
        }
        ps3_cursor.initialized = SDL_TRUE;
    }
    ps3_cursor.cursor = cursor;
    PS3_UpdateCursor();
    return 0;
}

static void PS3_MoveCursor(SDL_Cursor *cursor)
{
    (void)cursor;
    PS3_UpdateCursor();
}

static void PS3_FreeCursor(SDL_Cursor *cursor)
{
    PS3_CursorData *curdata = (PS3_CursorData *)cursor->driverdata;

    if (cursor == ps3_cursor.cursor) {
        ps3_cursor.cursor = NULL;
        PS3_UpdateCursor();
    }
    if (cursor == ps3_cursor.moved_cursor) {
        ps3_cursor.moved_cursor = NULL;
    }

    /* The video output may read the image until the next vertical blank */
    if (curdata->shown) {
        SDL_Delay(20);
    }
    rsxFree(curdata->image);
    SDL_free(curdata->pixels);
    SDL_free(curdata);
    SDL_free(cursor);
}

/* SDL's default cursor, twice as large on a 1080 line screen, so it looks the
   same size on any TV */
static SDL_Cursor *PS3_CreateDefaultCursor(_THIS)
{
    const int scale = (_this->num_displays > 0 && _this->displays[0].current_mode.h >= 1080) ? 2 : 1;
    const int w = DEFAULT_CWIDTH * scale, h = DEFAULT_CHEIGHT * scale;
    const int src_pitch = DEFAULT_CWIDTH / 8, pitch = w / 8;
    Uint8 data[(DEFAULT_CWIDTH * 2 / 8) * DEFAULT_CHEIGHT * 2];
    Uint8 mask[sizeof(data)];
    int x, y;

    SDL_zeroa(data);
    SDL_zeroa(mask);
    for (y = 0; y < h; ++y) {
        for (x = 0; x < w; ++x) {
            const int src = (y / scale) * src_pitch + (x / scale) / 8;
            const int src_bit = 7 - (x / scale) % 8;
            const int dst = y * pitch + x / 8;
            const int dst_bit = 7 - x % 8;

            data[dst] |= ((default_cdata[src] >> src_bit) & 1) << dst_bit;
            mask[dst] |= ((default_cmask[src] >> src_bit) & 1) << dst_bit;
        }
    }
    return SDL_CreateCursor(data, mask, w, h, DEFAULT_CHOTX * scale, DEFAULT_CHOTY * scale);
}

void PS3_SuspendCursor(void)
{
    ps3_cursor.suspended = SDL_TRUE;
    PS3_UpdateCursor();
}

void PS3_ResumeCursor(void)
{
    ps3_cursor.suspended = SDL_FALSE;
    PS3_UpdateCursor();
}

void PS3_RefreshCursor(void)
{
    PS3_UpdateCursor();
}

static void updateMouseButtons(_THIS, const CellMouseData *mouse);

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
        PS3_UpdateCursor();
    }
    else if (mouseinfo.status[0] != 1 && data->mouse_connected) // Disconnected
    {
        CellMouseData released;

        /* Buttons held when it was unplugged are released */
        SDL_zero(released);
        updateMouseButtons(_this, &released);
        data->mouse_connected = SDL_FALSE;
        PS3_UpdateCursor();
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

    mouse->CreateCursor = PS3_CreateCursor;
    mouse->ShowCursor = PS3_ShowCursor;
    mouse->MoveCursor = PS3_MoveCursor;
    mouse->FreeCursor = PS3_FreeCursor;
    mouse->SetRelativeMouseMode = PS3_SetRelativeMouseMode;
    mouse->WarpMouse = PS3_WarpMouse;

    SDL_SetDefaultCursor(PS3_CreateDefaultCursor(_this));

    // Support only one mouse for now
    cellMouseInit(1);

    data->mouse_connected = SDL_FALSE;
}

void
PS3_QuitMouse(_THIS)
{
    int i;

    /* SDL freed the cursors already */
    ps3_cursor.cursor = NULL;
    PS3_UpdateCursor();
    if (ps3_cursor.moved[0] || ps3_cursor.moved[1]) {
        SDL_Delay(20);
    }
    for (i = 0; i < 2; ++i) {
        if (ps3_cursor.moved[i]) {
            rsxFree(ps3_cursor.moved[i]);
        }
    }
    {
        /* The cursor can only be initialized once */
        const SDL_bool initialized = ps3_cursor.initialized;
        SDL_zero(ps3_cursor);
        ps3_cursor.initialized = initialized;
    }
    cellMouseEnd();
}

#endif /* SDL_VIDEO_DRIVER_PS3 */

/* vi: set ts=4 sw=4 expandtab: */
