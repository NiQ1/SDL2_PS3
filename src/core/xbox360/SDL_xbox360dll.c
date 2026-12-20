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

/* The start of SDL as a DLL (SDL.xex), built when the Xbox 360 projects are
   built with /p:SDLXbox360Library=Shared. It exports SDL's API, which a
   program imports through the import library (SDL.lib in the shared build's
   directory) in place of the static SDL.lib. */

#ifdef SDL_XBOX360_SHARED_LIBRARY

#include "SDL.h"
#include "SDL_syswm.h"
#include "SDL_vulkan.h"

#include <xtl.h>

#include "SDL_xbox360dll.h"

/* Every function in SDL's API, as dynapi lists them, through stubs (see
   SDL_xbox360dll.h). The system only finds a DLL's exports by number, so
   each gets the next one. */
SDL_X360_EXPORT_PADDING
#pragma warning(disable : 4996) /* exporting SDL_GetRevisionNumber() isn't using it */
enum { SDL_X360_FIRST_EXPORT = __COUNTER__ }; /* so that numbers start at 1 */
#define SDL_DYNAPI_PROC(rc, fn, params, args, ret) SDL_X360_EXPORT(fn, __COUNTER__)
#include "../../dynapi/SDL_dynapi_procs.h"
#undef SDL_DYNAPI_PROC

BOOL APIENTRY DllMain(HANDLE module, DWORD reason, LPVOID reserved)
{
    (void)module;
    (void)reason;
    (void)reserved;
    return TRUE;
}

#endif /* SDL_XBOX360_SHARED_LIBRARY */

/* vi: set ts=4 sw=4 expandtab: */
