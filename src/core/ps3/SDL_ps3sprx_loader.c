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

/* Loads a library's module before main() runs, when SDL and its companion
   libraries are built as PRX modules (/p:SDLPS3Library=Shared). This isn't
   part of any module: it's built into each library's stub library (such as
   SDL_stub.a), in the object every function's stub refers to, so that every
   program calling the library has it. A PS3 program has to load the modules
   it imports from itself; this way it needs no code for it.

   It's compiled with SDL_PS3_LOADER_LIBRARY defined as the library's name
   (SDL, SDL_mixer and so on), which is also its module's name and, with
   ".sprx", its file's. The companion libraries' loaders load SDL first.
   Whichever loader runs first loads SDL; the others find it loaded.

   A module is looked up in the program's directory, as SDL_LoadObject()
   does, and then in /app_home.

   The modules use the program's C library, whose exports (the SDK's
   libc_libent.o) are in SDL_stub.a's object with SDL's loader; the other
   loaders' references to them pull that in. Constructors run before the
   startup code registers the program's exports, so they're registered here
   first (the attempts after the first fail, which is ignored, as the
   startup code ignores its own). */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <cell/error.h>
#include <sys/paths.h>
#include <sys/prx.h>

#ifndef SDL_PS3_LOADER_LIBRARY
#error Define SDL_PS3_LOADER_LIBRARY as the library's name
#endif

#define SDL_PS3_STRINGIFY2(x) #x
#define SDL_PS3_STRINGIFY(x) SDL_PS3_STRINGIFY2(x)
#define SDL_PS3_LIBRARY_NAME SDL_PS3_STRINGIFY(SDL_PS3_LOADER_LIBRARY)

/* Every library's stub library has a loader, and the linker wants their
   functions named apart even though they're static */
#define SDL_PS3_CONCAT2(a, b) a##_##b
#define SDL_PS3_CONCAT(a, b) SDL_PS3_CONCAT2(a, b)
#define SDL_PS3_ReadBE SDL_PS3_CONCAT(SDL_PS3_ReadBE, SDL_PS3_LOADER_LIBRARY)
#define SDL_PS3_IsModuleFile SDL_PS3_CONCAT(SDL_PS3_IsModuleFile, SDL_PS3_LOADER_LIBRARY)
#define SDL_PS3_FindModule SDL_PS3_CONCAT(SDL_PS3_FindModule, SDL_PS3_LOADER_LIBRARY)
#define SDL_PS3_LoadModule SDL_PS3_CONCAT(SDL_PS3_LoadModule, SDL_PS3_LOADER_LIBRARY)
#define SDL_PS3_LoadModules SDL_PS3_CONCAT(SDL_PS3_LoadModules, SDL_PS3_LOADER_LIBRARY)

/* The C library's export entry, from libc_libent.o */
extern char sys_libc[];

static unsigned long long SDL_PS3_ReadBE(const unsigned char *bytes, int count)
{
    unsigned long long value = 0;

    while (count-- > 0) {
        value = (value << 8) | *bytes++;
    }
    return value;
}

/* Whether it's a whole signed executable (SELF), as SDL_LoadObject() checks,
   because the system can lock up for good when asked to load some broken
   files, such as an empty one */
static int SDL_PS3_IsModuleFile(const char *path)
{
    unsigned char header[32];
    unsigned long long header_len, data_len;
    long size;
    int ok;
    FILE *file = fopen(path, "rb");

    if (!file) {
        return 0;
    }
    ok = (fseek(file, 0, SEEK_END) == 0);
    size = ok ? ftell(file) : -1;
    ok = (size >= (long)sizeof(header) && fseek(file, 0, SEEK_SET) == 0 &&
          fread(header, sizeof(header), 1, file) == 1);
    fclose(file);
    if (!ok) {
        return 0;
    }
    header_len = SDL_PS3_ReadBE(&header[16], 8);
    data_len = SDL_PS3_ReadBE(&header[24], 8);
    return memcmp(header, "SCE\0", 4) == 0 &&
           SDL_PS3_ReadBE(&header[4], 4) == 2 &&
           SDL_PS3_ReadBE(&header[10], 2) == 1 &&
           header_len >= sizeof(header) && header_len <= (unsigned long long)size &&
           data_len <= (unsigned long long)size - header_len;
}

static int SDL_PS3_FindModule(const char *file, char *path, size_t size)
{
    char **argv = getargv();

    if (getargc() > 0 && argv && argv[0]) {
        const char *slash = strrchr(argv[0], '/');

        if (slash) {
            size_t dir_len = (size_t)(slash + 1 - argv[0]);

            if (dir_len + strlen(file) < size) {
                memcpy(path, argv[0], dir_len);
                strcpy(path + dir_len, file);
                if (SDL_PS3_IsModuleFile(path)) {
                    return 1;
                }
            }
        }
    }
    snprintf(path, size, "%s/%s", SYS_APP_HOME, file);
    return SDL_PS3_IsModuleFile(path);
}

static void SDL_PS3_LoadModule(const char *name)
{
    char file[64];
    char path[1024];
    sys_prx_id_t id;
    int result, modres = 0;

    if (sys_prx_get_module_id_by_name(name, 0, NULL) >= CELL_OK) {
        return; /* already loaded */
    }
    snprintf(file, sizeof(file), "%s.sprx", name);
    if (!SDL_PS3_FindModule(file, path, sizeof(path))) {
        fprintf(stderr, "SDL: couldn't find %s\n", file);
        exit(EXIT_FAILURE);
    }
    id = sys_prx_load_module(path, 0, NULL);
    if (id < CELL_OK) {
        fprintf(stderr, "SDL: couldn't load %s: 0x%08x\n", path, (unsigned int)id);
        exit(EXIT_FAILURE);
    }
    result = sys_prx_start_module(id, 0, NULL, &modres, 0, NULL);
    if (result != CELL_OK || modres != SYS_PRX_RESIDENT) {
        fprintf(stderr, "SDL: couldn't start %s: 0x%08x, %d\n", path, (unsigned int)result, modres);
        exit(EXIT_FAILURE);
    }
}

static void SDL_PS3_LoadModules(void) __attribute__((constructor));

static void SDL_PS3_LoadModules(void)
{
    sys_prx_register_library(sys_libc);
    SDL_PS3_LoadModule("SDL");
    if (strcmp(SDL_PS3_LIBRARY_NAME, "SDL") != 0) {
        SDL_PS3_LoadModule(SDL_PS3_LIBRARY_NAME);
    }
}

/* vi: set ts=4 sw=4 expandtab: */
