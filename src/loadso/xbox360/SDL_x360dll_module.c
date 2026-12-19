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

/* The start of an Xbox 360 DLL that SDL_LoadObject() can load; see
   SDL_x360dll.h. This file isn't part of SDL itself: it's built into each
   DLL, together with a table of what the DLL exports:

       const SDL_X360DLLExport SDL_X360DLL_exports[] = {
           { "mpg123_init", (void *)mpg123_init },
           ...
           { NULL, NULL }
       };

   The DLL is linked with SDL_x360dll.def, which exports SDL_X360DLL_Info as
   number 1, and with the entry point _DllMainCRTStartup, which starts the
   DLL's own copy of the C library and then calls DllMain(). The DLL has its
   own C library heap, so memory it allocates must be freed by the DLL too
   (the decoder libraries' APIs already work that way). */

#include <xtl.h>

#include "SDL_x360dll.h"

extern const SDL_X360DLLExport SDL_X360DLL_exports[];

const SDL_X360DLLInfo SDL_X360DLL_Info = {
    SDL_X360_DLL_MAGIC,
    SDL_X360_DLL_VERSION,
    sizeof(SDL_X360DLLInfo),
    SDL_X360DLL_exports
};

BOOL APIENTRY DllMain(HANDLE module, DWORD reason, LPVOID reserved)
{
    (void)module;
    (void)reason;
    (void)reserved;
    return TRUE;
}

/* vi: set ts=4 sw=4 expandtab: */
