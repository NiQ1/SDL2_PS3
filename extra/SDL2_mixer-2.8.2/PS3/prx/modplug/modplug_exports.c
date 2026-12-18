/*
  SDL_mixer:  An audio mixer library based on the SDL library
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

/* What modplug.sprx exports: the libmodplug functions music_modplug.c
   loads (this libmodplug has no ModPlug_Tell, which is optional there).
   Loading, unloading and reading are ps3modplug.cpp's, which mixes on an
   SPU. */

#include "SDL_ps3prx.h"

#include <modplug.h>

#define EXPORT(f) { #f, (void *)f }
#define EXPORT_AS(name, f) { #name, (void *)f }

extern ModPlugFile *PS3ModPlug_Load(const void *data, int size);
extern void PS3ModPlug_Unload(ModPlugFile *file);
extern int PS3ModPlug_Read(ModPlugFile *file, void *buffer, int size);

const SDL_PS3PRXExport SDL_PS3PRX_exports[] = {
    EXPORT_AS(ModPlug_Load, PS3ModPlug_Load),
    EXPORT_AS(ModPlug_Unload, PS3ModPlug_Unload),
    EXPORT_AS(ModPlug_Read, PS3ModPlug_Read),
    EXPORT(ModPlug_Seek),
    EXPORT(ModPlug_SeekOrder),
    EXPORT(ModPlug_GetLength),
    EXPORT(ModPlug_GetSettings),
    EXPORT(ModPlug_SetSettings),
    EXPORT(ModPlug_SetMasterVolume),
    EXPORT(ModPlug_GetName),
    { NULL, NULL }
};

/* vi: set ts=4 sw=4 expandtab: */
