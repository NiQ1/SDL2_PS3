/*
  Simple DirectMedia Layer
  Copyright (C) 1997-2026 Sam Lantinga <slouken@libsdl.org>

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

/* Message boxes with the system's message box. It has up to 3 buttons with
   the game's labels, in a column, picked with A; B closes it. The system
   draws it when the game shows a frame: while it's open, the renderer
   shows its last frame again, and without a renderer, a temporary Direct3D
   device shows black frames. */

#include "SDL_messagebox.h"
#include "SDL_timer.h"
#include "../../core/xbox360/SDL_xbox360.h"
#include "SDL_xbox360messagebox.h"

#include <d3d9.h>

/* The longest title and message the box takes, in characters */
#define XBOX360_MSGBOX_TITLE_SIZE   64
#define XBOX360_MSGBOX_MESSAGE_SIZE 512
#define XBOX360_MSGBOX_BUTTON_SIZE  32

/* UTF-8 to the system's UTF-16, cut at a character to fit */
static void XBOX360_ToWide(const char *text, WCHAR *wide, int size)
{
    char *cut;
    size_t length;

    wide[0] = 0;
    if (!text || MultiByteToWideChar(CP_UTF8, 0, text, -1, wide, size) != 0) {
        return;
    }
    cut = SDL_strdup(text);
    if (!cut) {
        return;
    }
    for (length = SDL_strlen(cut); length > 0; --length) {
        SDL_utf8strlcpy(cut, text, length + 1);
        if (MultiByteToWideChar(CP_UTF8, 0, cut, -1, wide, size) != 0) {
            break;
        }
        length = SDL_strlen(cut);
    }
    if (length == 0) {
        wide[0] = 0;
    }
    SDL_free(cut);
}

/* Black frames for the message box when there's no renderer */
typedef struct XBOX360_MessageBoxFrames
{
    Direct3D *d3d;
    D3DDevice *device;
} XBOX360_MessageBoxFrames;

static void XBOX360_EndFrames(XBOX360_MessageBoxFrames *frames)
{
    if (frames->device) {
        IDirect3DDevice9_Release(frames->device);
        frames->device = NULL;
    }
    if (frames->d3d) {
        IDirect3D9_Release(frames->d3d);
        frames->d3d = NULL;
    }
}

static int XBOX360_BeginFrames(XBOX360_MessageBoxFrames *frames)
{
    D3DPRESENT_PARAMETERS pparams;
    XVIDEO_MODE mode;
    HRESULT result;

    SDL_zerop(frames);
    if (XBOX360_HasSystemUIFrameFunc()) {
        return 0; /* the renderer shows frames */
    }

    frames->d3d = Direct3DCreate9(D3D_SDK_VERSION);
    if (!frames->d3d) {
        return SDL_SetError("Direct3DCreate9() failed");
    }
    SDL_zero(mode);
    XGetVideoMode(&mode);
    SDL_zero(pparams);
    pparams.BackBufferWidth = (mode.fIsWideScreen && mode.fIsHiDef) ? 1280 : 640;
    pparams.BackBufferHeight = (mode.fIsWideScreen && mode.fIsHiDef) ? 720 : 480;
    pparams.BackBufferFormat = D3DFMT_X8R8G8B8;
    pparams.BackBufferCount = 1;
    pparams.MultiSampleType = D3DMULTISAMPLE_NONE;
    pparams.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pparams.PresentationInterval = D3DPRESENT_INTERVAL_ONE;
    result = IDirect3D9_CreateDevice(frames->d3d, 0, D3DDEVTYPE_HAL, NULL, D3DCREATE_HARDWARE_VERTEXPROCESSING,
                                     &pparams, &frames->device);
    if (FAILED(result) || !frames->device) {
        frames->device = NULL;
        XBOX360_EndFrames(frames);
        return WIN_SetErrorFromHRESULT("CreateDevice()", result);
    }
    return 0;
}

static void XBOX360_ShowFrame(XBOX360_MessageBoxFrames *frames)
{
    if (frames->device) {
        IDirect3DDevice9_Clear(frames->device, 0, NULL, D3DCLEAR_TARGET, D3DCOLOR_XRGB(0, 0, 0), 0.0f, 0);
        IDirect3DDevice9_Present(frames->device, NULL, NULL, NULL, NULL);
    } else {
        XBOX360_SystemUIFrame();
    }
}

static int XBOX360_FindButton(const SDL_MessageBoxData *messageboxdata, Uint32 flag)
{
    int i;

    for (i = 0; i < messageboxdata->numbuttons; ++i) {
        if (messageboxdata->buttons[i].flags & flag) {
            return i;
        }
    }
    return -1;
}

int XBOX360_ShowMessageBox(const SDL_MessageBoxData *messageboxdata, int *buttonid)
{
    WCHAR title[XBOX360_MSGBOX_TITLE_SIZE];
    WCHAR message[XBOX360_MSGBOX_MESSAGE_SIZE];
    WCHAR labels[XMB_MAXBUTTONS][XBOX360_MSGBOX_BUTTON_SIZE];
    LPCWSTR buttons[XMB_MAXBUTTONS];
    int order[XMB_MAXBUTTONS]; /* the SDL button of each of the box's */
    const int count = messageboxdata->numbuttons;
    int i, focus = 0, escape;
    DWORD flags, rc;
    Uint32 start;
    MESSAGEBOX_RESULT result;
    XOVERLAPPED overlapped;
    XBOX360_MessageBoxFrames frames;

    if (count > XMB_MAXBUTTONS) {
        return SDL_SetError("The Xbox 360's message box has up to %d buttons", XMB_MAXBUTTONS);
    }

    XBOX360_ToWide(messageboxdata->title, title, SDL_arraysize(title));
    XBOX360_ToWide(messageboxdata->message, message, SDL_arraysize(message));

    /* The buttons are in a column, top to bottom for left to right; with
       none, there's still OK to close it */
    if (count == 0) {
        XBOX360_ToWide("OK", labels[0], SDL_arraysize(labels[0]));
        buttons[0] = labels[0];
        order[0] = -1;
    }
    for (i = 0; i < count; ++i) {
        const int button = (messageboxdata->flags & SDL_MESSAGEBOX_BUTTONS_RIGHT_TO_LEFT) ? count - 1 - i : i;

        XBOX360_ToWide(messageboxdata->buttons[button].text, labels[i], SDL_arraysize(labels[i]));
        buttons[i] = labels[i];
        order[i] = button;
        if (messageboxdata->buttons[button].flags & SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT) {
            focus = i;
        }
    }
    escape = XBOX360_FindButton(messageboxdata, SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT);

    if (messageboxdata->flags & SDL_MESSAGEBOX_ERROR) {
        flags = XMB_ERRORICON;
    } else if (messageboxdata->flags & SDL_MESSAGEBOX_WARNING) {
        flags = XMB_WARNINGICON;
    } else if (messageboxdata->flags & SDL_MESSAGEBOX_INFORMATION) {
        flags = XMB_ALERTICON;
    } else {
        flags = XMB_NOICON;
    }

    if (XBOX360_BeginFrames(&frames) < 0) {
        return -1;
    }
    /* Right after another of the system's screens closed, the system
       refuses to show one for a moment */
    start = SDL_GetTicks();
    for (;;) {
        SDL_zero(overlapped);
        SDL_zero(result);
        rc = XShowMessageBoxUI(XUSER_INDEX_ANY, title, message, count ? count : 1, buttons, focus, flags,
                               &result, &overlapped);
        if (rc != ERROR_ACCESS_DENIED || SDL_TICKS_PASSED(SDL_GetTicks(), start + XBOX360_SYSTEM_UI_BUSY_WAIT)) {
            break;
        }
        XBOX360_ShowFrame(&frames);
    }
    if (rc != ERROR_IO_PENDING) {
        XBOX360_EndFrames(&frames);
        return SDL_SetError("XShowMessageBoxUI() failed (error %lu)", (unsigned long)rc);
    }
    while (!XHasOverlappedIoCompleted(&overlapped)) {
        XBOX360_ShowFrame(&frames);
    }
    rc = XGetOverlappedResult(&overlapped, NULL, TRUE);
    XBOX360_EndFrames(&frames);

    if (rc == ERROR_SUCCESS) {
        *buttonid = (result.dwButtonPressed < (DWORD)SDL_max(count, 1)) ? order[result.dwButtonPressed] : -1;
        if (*buttonid >= 0) {
            *buttonid = messageboxdata->buttons[*buttonid].buttonid;
        }
    } else {
        /* B closes it with an error (ERROR_FUNCTION_FAILED), and picks the
           button Escape would */
        *buttonid = (escape >= 0) ? messageboxdata->buttons[escape].buttonid : -1;
    }
    return 0;
}

#endif /* SDL_VIDEO_DRIVER_XBOX360 */

/* vi: set ts=4 sw=4 expandtab: */
