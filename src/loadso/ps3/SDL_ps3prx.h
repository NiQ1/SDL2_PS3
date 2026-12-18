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

/* How SDL_LoadObject() talks to a PS3 PRX module.

   SDL_LoadObject() loads the module and starts it with a pointer to this
   structure. The module keeps the program's memory functions, so that
   everything it allocates comes from the program's heap, and fills in a
   function that finds its exported functions by name, which
   SDL_LoadFunction() calls. A module can also ask for a few of SDL's own
   functions (SDL_PS3PRX_GetProgramFunction(); see SDL_sysloadso.c for
   which), as it can't link with SDL itself.

   A module gets this with SDL_ps3prx_module.c and a table of its exports
   (see that file). This header is used by both sides, so it only uses the
   C library's types. */

#ifndef SDL_ps3prx_h_
#define SDL_ps3prx_h_

#include <stddef.h>
#include <stdint.h>

#define SDL_PS3_PRX_VERSION 2

typedef struct SDL_PS3PRXStart
{
    uint32_t version; /* SDL_PS3_PRX_VERSION */
    uint32_t size;    /* sizeof(SDL_PS3PRXStart) */

    /* Given to the module: the program's memory functions */
    void *(*malloc_func)(size_t size);
    void *(*calloc_func)(size_t nmemb, size_t size);
    void *(*realloc_func)(void *mem, size_t size);
    void (*free_func)(void *mem);

    /* Given to the module: finds one of the SDL functions modules may use,
       or NULL */
    void *(*get_program_function)(const char *name);

    /* Filled in by the module: finds an exported function, or NULL */
    void *(*get_function)(const char *name);
} SDL_PS3PRXStart;

/* A module's exports, ended by an entry with a NULL name */
typedef struct SDL_PS3PRXExport
{
    const char *name;
    void *function;
} SDL_PS3PRXExport;

/* In a module (SDL_ps3prx_module.c): get_program_function() */
#ifdef SDL_PS3PRX_NAME
#ifdef __cplusplus
extern "C"
#endif
void *SDL_PS3PRX_GetProgramFunction(const char *name);
#endif

#endif /* SDL_ps3prx_h_ */

/* vi: set ts=4 sw=4 expandtab: */
