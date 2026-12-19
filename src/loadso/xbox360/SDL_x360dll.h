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

/* How SDL_LoadObject() finds the functions in an Xbox 360 DLL.

   The Xbox 360's GetProcAddress() only finds exports by number (ordinal),
   not by name, so each DLL exports one thing, number 1: an
   SDL_X360DLLInfo, which holds a table of the DLL's functions by name.
   SDL_LoadFunction() looks names up in that table.

   A DLL gets this with SDL_x360dll_module.c, SDL_x360dll.def and a table of
   its exports (see SDL_x360dll_module.c). This header is used by both sides,
   so it only uses the C library's types. */

#ifndef SDL_x360dll_h_
#define SDL_x360dll_h_

#define SDL_X360_DLL_MAGIC   0x53444C58 /* "SDLX" */
#define SDL_X360_DLL_VERSION 1

/* A DLL's exports, ended by an entry with a NULL name */
typedef struct SDL_X360DLLExport
{
    const char *name;
    void *function;
} SDL_X360DLLExport;

/* What a DLL exports as number 1 */
typedef struct SDL_X360DLLInfo
{
    unsigned int magic;   /* SDL_X360_DLL_MAGIC */
    unsigned int version; /* SDL_X360_DLL_VERSION */
    unsigned int size;    /* sizeof(SDL_X360DLLInfo) */
    const SDL_X360DLLExport *exports;
} SDL_X360DLLInfo;

#endif /* SDL_x360dll_h_ */

/* vi: set ts=4 sw=4 expandtab: */
