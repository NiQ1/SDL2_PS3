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

#ifdef __XBOX360__

/* The Xbox 360 reuses SDL's Win32 thread and timer code; these are the
   helpers from core/windows/SDL_windows.c that it needs. And the path
   conversion its files and filesystem operations share. */

#include "../windows/SDL_windows.h"
#include "SDL_error.h"
#include "SDL_xbox360.h"

/* Sets an error message based on an HRESULT (the XDK has no FormatMessage()) */
int WIN_SetErrorFromHRESULT(const char *prefix, HRESULT hr)
{
    SDL_SetError("%s%serror 0x%.8lx", prefix ? prefix : "", prefix ? ": " : "", (unsigned long)hr);
    return -1;
}

/* Sets an error message based on GetLastError() */
int WIN_SetError(const char *prefix)
{
    return WIN_SetErrorFromHRESULT(prefix, GetLastError());
}

char *XBOX360_ConvertPath(const char *path)
{
    const char *prefix = "";
    char *result;
    size_t i;

    if (!SDL_strchr(path, ':')) {
        /* Relative to the game's folder; "./" and leading separators add
           nothing to that */
        prefix = "game:\\";
        for (;;) {
            if (*path == '/' || *path == '\\') {
                ++path;
            } else if (path[0] == '.' && (path[1] == '/' || path[1] == '\\')) {
                path += 2;
            } else {
                break;
            }
        }
    }
    if (SDL_asprintf(&result, "%s%s", prefix, path) < 0) {
        SDL_OutOfMemory();
        return NULL;
    }
    for (i = 0; result[i]; ++i) {
        if (result[i] == '/') {
            result[i] = '\\';
        }
    }
    return result;
}

static XBOX360_SystemUIFrameFunc XBOX360_system_ui_frame;
static void *XBOX360_system_ui_frame_data;

void XBOX360_SetSystemUIFrameFunc(XBOX360_SystemUIFrameFunc func, void *userdata)
{
    XBOX360_system_ui_frame = func;
    XBOX360_system_ui_frame_data = userdata;
}

void XBOX360_SystemUIFrame(void)
{
    if (!XBOX360_system_ui_frame || !XBOX360_system_ui_frame(XBOX360_system_ui_frame_data)) {
        Sleep(16);
    }
}

SDL_bool XBOX360_HasSystemUIFrameFunc(void)
{
    return XBOX360_system_ui_frame ? SDL_TRUE : SDL_FALSE;
}

DWORD XBOX360_WaitForSystemUI(XOVERLAPPED *overlapped, DWORD rc)
{
    if (rc != ERROR_IO_PENDING) {
        return rc;
    }
    while (!XHasOverlappedIoCompleted(overlapped)) {
        XBOX360_SystemUIFrame();
    }
    return XGetOverlappedResult(overlapped, NULL, TRUE);
}

#endif /* __XBOX360__ */

/* vi: set ts=4 sw=4 expandtab: */
