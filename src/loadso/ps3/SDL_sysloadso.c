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

#ifdef SDL_LOADSO_PS3

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */
/* System dependent library loading routines                           */

/* Loads PRX modules (.sprx files) built with SDL_ps3prx_module.c; see
   SDL_ps3prx.h. A name that isn't an absolute path is looked up in the
   program's directory (SDL_GetBasePath()). */

#include "SDL_loadso.h"
#include "SDL_filesystem.h"
#include "SDL_rwops.h"
#include "SDL_hints.h"
#include "SDL_system.h"
#include "SDL_ps3prx.h"

#include <cell/error.h>
#include <sys/prx.h>

/* The modules use the program's C library (they can't have their own,
   because the C library's thread-local variables can't be in a module).
   The build merges the C library's export table (the SDK's libc_libent.o)
   into this file's object, so that programs using SDL_LoadObject() export
   it. */

typedef struct
{
    sys_prx_id_t id;
    void *(*get_function)(const char *name);
} PS3_LoadedObject;

static void *PS3_Malloc(size_t size)
{
    return SDL_malloc(size);
}

static void *PS3_Calloc(size_t nmemb, size_t size)
{
    return SDL_calloc(nmemb, size);
}

static void *PS3_Realloc(void *mem, size_t size)
{
    return SDL_realloc(mem, size);
}

static void PS3_Free(void *mem)
{
    SDL_free(mem);
}

/* The SDL functions a module may ask for. A module can't link with SDL,
   so this is how one that uses an SPU gets SDL's SPURS instance. */
static const struct
{
    const char *name;
    void *function;
} PS3_ProgramFunctions[] = {
    { "SDL_PS3AcquireSPURS", (void *)SDL_PS3AcquireSPURS },
    { "SDL_PS3ReleaseSPURS", (void *)SDL_PS3ReleaseSPURS },
    { "SDL_GetHintBoolean", (void *)SDL_GetHintBoolean },
};

static void *PS3_GetProgramFunction(const char *name)
{
    size_t i;

    for (i = 0; i < SDL_arraysize(PS3_ProgramFunctions); ++i) {
        if (SDL_strcmp(PS3_ProgramFunctions[i].name, name) == 0) {
            return PS3_ProgramFunctions[i].function;
        }
    }
    return NULL;
}

static Uint64 PS3_ReadBE(const Uint8 *bytes, int count)
{
    Uint64 value = 0;

    while (count-- > 0) {
        value = (value << 8) | *bytes++;
    }
    return value;
}

/* Checks that the file is a whole signed executable (SELF), because the
   system can lock up for good when asked to load some broken files, such as
   an empty one. The header starts with the magic "SCE\0", the version (2),
   the key revision, the type (1 for SELF), the metadata offset, the header's
   length and the data's length, all big-endian. */
static int PS3_CheckModuleFile(const char *path)
{
    SDL_RWops *rw;
    Uint8 header[32];
    Sint64 size;
    Uint64 header_len, data_len;
    int ok;

    rw = SDL_RWFromFile(path, "rb");
    if (!rw) {
        return SDL_SetError("Failed loading %s: %s", path, SDL_GetError());
    }
    size = SDL_RWsize(rw);
    ok = (size >= (Sint64)sizeof(header) && SDL_RWread(rw, header, sizeof(header), 1) == 1);
    SDL_RWclose(rw);
    if (ok) {
        header_len = PS3_ReadBE(&header[16], 8);
        data_len = PS3_ReadBE(&header[24], 8);
        ok = (SDL_memcmp(header, "SCE\0", 4) == 0 &&
              PS3_ReadBE(&header[4], 4) == 2 &&
              PS3_ReadBE(&header[10], 2) == 1 &&
              header_len >= sizeof(header) && header_len <= (Uint64)size &&
              data_len <= (Uint64)size - header_len);
    }
    if (!ok) {
        return SDL_SetError("Failed loading %s: not a complete PRX module", path);
    }
    return 0;
}

void *SDL_LoadObject(const char *sofile)
{
    PS3_LoadedObject *object;
    SDL_PS3PRXStart start;
    char *path;
    sys_prx_id_t id;
    int result, modres = 0;

    if (!sofile) {
        SDL_InvalidParamError("sofile");
        return NULL;
    }

    if (sofile[0] == '/') {
        path = SDL_strdup(sofile);
    } else {
        char *base = SDL_GetBasePath();
        size_t len;

        if (!base) {
            return NULL;
        }
        len = SDL_strlen(base) + SDL_strlen(sofile) + 1;
        path = (char *)SDL_malloc(len);
        if (path) {
            SDL_snprintf(path, len, "%s%s", base, sofile);
        }
        SDL_free(base);
    }
    if (!path) {
        SDL_OutOfMemory();
        return NULL;
    }

    if (PS3_CheckModuleFile(path) < 0) {
        SDL_free(path);
        return NULL;
    }

    id = sys_prx_load_module(path, 0, NULL);
    if (id < 0) {
        SDL_SetError("Failed loading %s: sys_prx_load_module() returned 0x%08x", path, (unsigned int)id);
        SDL_free(path);
        return NULL;
    }

    SDL_zero(start);
    start.version = SDL_PS3_PRX_VERSION;
    start.size = (uint32_t)sizeof(start);
    start.malloc_func = PS3_Malloc;
    start.calloc_func = PS3_Calloc;
    start.realloc_func = PS3_Realloc;
    start.free_func = PS3_Free;
    start.get_program_function = PS3_GetProgramFunction;
    result = sys_prx_start_module(id, sizeof(start), &start, &modres, 0, NULL);
    if (result != CELL_OK || modres != SYS_PRX_RESIDENT || !start.get_function) {
        SDL_SetError("Failed loading %s: it didn't start (0x%08x, %d)", path, (unsigned int)result, modres);
        if (result == CELL_OK && modres == SYS_PRX_RESIDENT) {
            sys_prx_stop_module(id, 0, NULL, &modres, 0, NULL);
        }
        sys_prx_unload_module(id, 0, NULL);
        SDL_free(path);
        return NULL;
    }
    SDL_free(path);

    object = (PS3_LoadedObject *)SDL_malloc(sizeof(*object));
    if (!object) {
        sys_prx_stop_module(id, 0, NULL, &modres, 0, NULL);
        sys_prx_unload_module(id, 0, NULL);
        SDL_OutOfMemory();
        return NULL;
    }
    object->id = id;
    object->get_function = start.get_function;
    return object;
}

void *SDL_LoadFunction(void *handle, const char *name)
{
    PS3_LoadedObject *object = (PS3_LoadedObject *)handle;
    void *symbol;

    if (!object || !name) {
        SDL_InvalidParamError(!object ? "handle" : "name");
        return NULL;
    }
    symbol = object->get_function(name);
    if (!symbol) {
        SDL_SetError("Failed loading %s: not exported by the module", name);
    }
    return symbol;
}

void SDL_UnloadObject(void *handle)
{
    PS3_LoadedObject *object = (PS3_LoadedObject *)handle;
    int modres;

    if (object) {
        sys_prx_stop_module(object->id, 0, NULL, &modres, 0, NULL);
        sys_prx_unload_module(object->id, 0, NULL);
        SDL_free(object);
    }
}

#endif /* SDL_LOADSO_PS3 */

/* vi: set ts=4 sw=4 expandtab: */
