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
   helpers from core/windows/SDL_windows.c that it needs. */

#include "../windows/SDL_windows.h"
#include "SDL_error.h"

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

#endif /* __XBOX360__ */

/* vi: set ts=4 sw=4 expandtab: */
