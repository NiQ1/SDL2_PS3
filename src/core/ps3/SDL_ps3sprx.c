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

/* The start of SDL as a PRX module (SDL.sprx), built when the PS3 projects
   are built with /p:SDLPS3Library=Shared. It exports SDL's API as the
   library "SDL", whose stub library (SDL_stub.a) a program links in place of
   SDL.a. The stub library also has SDL_ps3sprx_loader.c, which loads this
   module before main() runs. */

#ifdef SDL_PS3_SHARED_LIBRARY

#include "SDL.h"
#include "SDL_syswm.h"
#include "SDL_vulkan.h"

#include <sys/prx.h>

SYS_MODULE_INFO(SDL, 0, 1, 0);
SYS_MODULE_START(SDL_PS3_ModuleStart);
SYS_MODULE_STOP(SDL_PS3_ModuleStop);

SYS_LIB_DECLARE(SDL, SYS_LIB_AUTO_EXPORT | SYS_LIB_WEAK_IMPORT);

/* Every function in SDL's API, as dynapi lists them (the PS3's own too) */
#define SDL_DYNAPI_PROC(rc, fn, params, args, ret) SYS_LIB_EXPORT(fn, SDL);
#include "../../dynapi/SDL_dynapi_procs.h"
#undef SDL_DYNAPI_PROC

int SDL_PS3_ModuleStart(unsigned int args, void *argp);
int SDL_PS3_ModuleStop(unsigned int args, void *argp);

int SDL_PS3_ModuleStart(unsigned int args, void *argp)
{
    (void)args;
    (void)argp;
    return SYS_PRX_RESIDENT;
}

int SDL_PS3_ModuleStop(unsigned int args, void *argp)
{
    (void)args;
    (void)argp;
    return SYS_PRX_STOP_OK;
}

#endif /* SDL_PS3_SHARED_LIBRARY */

/* vi: set ts=4 sw=4 expandtab: */
