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

#ifdef SDL_LOADSO_XBOX360

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */
/* System dependent library loading routines                           */

/* Loads DLLs built with SDL_x360dll_module.c; see SDL_x360dll.h. A name
   without a device (such as "mpg123.xex") is looked up in the program's
   directory, game:\. */

#include "SDL_loadso.h"
#include "../../core/windows/SDL_windows.h"
#include "SDL_x360dll.h"

typedef struct
{
    HMODULE module;
    const SDL_X360DLLExport *exports;
} X360_LoadedObject;

void *SDL_LoadObject(const char *sofile)
{
    X360_LoadedObject *object;
    const SDL_X360DLLInfo *info;
    HMODULE module;
    char *path;
    size_t len;

    if (!sofile) {
        SDL_InvalidParamError("sofile");
        return NULL;
    }

    if (SDL_strchr(sofile, ':')) {
        path = SDL_strdup(sofile);
    } else {
        len = SDL_strlen("game:\\") + SDL_strlen(sofile) + 1;
        path = (char *)SDL_malloc(len);
        if (path) {
            SDL_snprintf(path, len, "game:\\%s", sofile);
        }
    }
    if (!path) {
        SDL_OutOfMemory();
        return NULL;
    }

    module = LoadLibraryA(path);
    if (!module) {
        SDL_SetError("Failed loading %s: error %lu", path, (unsigned long)GetLastError());
        SDL_free(path);
        return NULL;
    }

    /* The DLL's export number 1 is its SDL_X360DLLInfo */
    info = (const SDL_X360DLLInfo *)GetProcAddress(module, (LPCSTR)1);
    if (!info || info->magic != SDL_X360_DLL_MAGIC || info->version != SDL_X360_DLL_VERSION ||
        info->size < sizeof(*info) || !info->exports) {
        SDL_SetError("Failed loading %s: not a DLL made for SDL_LoadObject()", path);
        FreeLibrary(module);
        SDL_free(path);
        return NULL;
    }
    SDL_free(path);

    object = (X360_LoadedObject *)SDL_malloc(sizeof(*object));
    if (!object) {
        FreeLibrary(module);
        SDL_OutOfMemory();
        return NULL;
    }
    object->module = module;
    object->exports = info->exports;
    return object;
}

void *SDL_LoadFunction(void *handle, const char *name)
{
    X360_LoadedObject *object = (X360_LoadedObject *)handle;
    const SDL_X360DLLExport *entry;

    if (!object || !name) {
        SDL_InvalidParamError(!object ? "handle" : "name");
        return NULL;
    }
    for (entry = object->exports; entry->name; ++entry) {
        if (SDL_strcmp(entry->name, name) == 0) {
            return entry->function;
        }
    }
    SDL_SetError("Failed loading %s: not exported", name);
    return NULL;
}

void SDL_UnloadObject(void *handle)
{
    X360_LoadedObject *object = (X360_LoadedObject *)handle;

    if (object) {
        FreeLibrary(object->module);
        SDL_free(object);
    }
}

#endif /* SDL_LOADSO_XBOX360 */

/* vi: set ts=4 sw=4 expandtab: */
