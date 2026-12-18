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

/* The start of a PS3 PRX module that SDL_LoadObject() can load; see
   SDL_ps3prx.h. This file isn't part of SDL itself: it's built into each
   module, together with a table of what the module exports:

       const SDL_PS3PRXExport SDL_PS3PRX_exports[] = {
           { "mpg123_init", (void *)mpg123_init },
           ...
           { NULL, NULL }
       };

   The module is named by defining SDL_PS3PRX_NAME (an identifier, such as
   SDL_mpg123) when this file is compiled.

   The C library's malloc(), calloc(), realloc() and free() are replaced by
   ones that use the program's heap, so that the module's memory is counted
   and freed with the program's, and the module needs no heap of its own.
   Nothing may be allocated before the module is started.

   abort() is replaced too: the C library's version ends the program through
   exit(), which only a program has, not a module. */

#include "SDL_ps3prx.h"

#include <stdlib.h>
#include <string.h>
#include <sys/process.h>
#include <sys/prx.h>

#ifndef SDL_PS3PRX_NAME
#error Define SDL_PS3PRX_NAME as the name of the module
#endif

/* SYS_MODULE_INFO() turns its name into a string as given, so it's passed
   through another macro to use the name SDL_PS3PRX_NAME stands for */
#define SDL_PS3PRX_MODULE_INFO(name) SYS_MODULE_INFO(name, 0, 1, 0)
SDL_PS3PRX_MODULE_INFO(SDL_PS3PRX_NAME);
SYS_MODULE_START(SDL_PS3PRX_Start);
SYS_MODULE_STOP(SDL_PS3PRX_Stop);

extern const SDL_PS3PRXExport SDL_PS3PRX_exports[];

static void *(*prx_malloc)(size_t size);
static void *(*prx_calloc)(size_t nmemb, size_t size);
static void *(*prx_realloc)(void *mem, size_t size);
static void (*prx_free)(void *mem);
static void *(*prx_get_program_function)(const char *name);

void *malloc(size_t size)
{
    return prx_malloc(size);
}

void *calloc(size_t nmemb, size_t size)
{
    return prx_calloc(nmemb, size);
}

void *realloc(void *mem, size_t size)
{
    return prx_realloc(mem, size);
}

void free(void *mem)
{
    prx_free(mem);
}

void abort(void)
{
    sys_process_exit(EXIT_FAILURE);
    for (;;) {
    }
}

void *SDL_PS3PRX_GetProgramFunction(const char *name)
{
    return prx_get_program_function(name);
}

static void *SDL_PS3PRX_GetFunction(const char *name)
{
    const SDL_PS3PRXExport *entry;

    for (entry = SDL_PS3PRX_exports; entry->name; ++entry) {
        if (strcmp(entry->name, name) == 0) {
            return entry->function;
        }
    }
    return NULL;
}

int SDL_PS3PRX_Start(unsigned int args, void *argp)
{
    SDL_PS3PRXStart *start = (SDL_PS3PRXStart *)argp;

    if (args < sizeof(*start) || !start || start->version != SDL_PS3_PRX_VERSION ||
        start->size < sizeof(*start)) {
        return SYS_PRX_NO_RESIDENT;
    }
    prx_malloc = start->malloc_func;
    prx_calloc = start->calloc_func;
    prx_realloc = start->realloc_func;
    prx_free = start->free_func;
    prx_get_program_function = start->get_program_function;
    start->get_function = SDL_PS3PRX_GetFunction;
    return SYS_PRX_RESIDENT;
}

int SDL_PS3PRX_Stop(unsigned int args, void *argp)
{
    (void)args;
    (void)argp;
    return SYS_PRX_STOP_OK;
}

/* vi: set ts=4 sw=4 expandtab: */
