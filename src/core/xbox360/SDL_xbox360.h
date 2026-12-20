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

#ifndef SDL_xbox360_h_
#define SDL_xbox360_h_

/* The Xbox 360's file paths take only '\' as a separator and have no
   current directory. This returns a path to SDL_free() that the system
   takes: '/' becomes '\', and a relative path (one without a drive, such
   as "data/level1.dat") is taken from the game's folder, game:\, the base
   path. NULL if out of memory. */
extern char *XBOX360_ConvertPath(const char *path);

/* The system draws its own UI (the Guide, the sign-in screen, the storage
   device selector and so on) when the game shows a frame, so while SDL
   waits for that UI, the renderer shows its last frame again. It registers
   a function that does that, which returns SDL_FALSE if it can't (on a
   thread other than the one that renders, which keeps rendering); NULL
   unregisters it. */
typedef SDL_bool (*XBOX360_SystemUIFrameFunc)(void *userdata);
extern void XBOX360_SetSystemUIFrameFunc(XBOX360_SystemUIFrameFunc func, void *userdata);

/* While waiting for system UI: shows a frame, or else sleeps for one */
extern void XBOX360_SystemUIFrame(void);

#endif /* SDL_xbox360_h_ */

/* vi: set ts=4 sw=4 expandtab: */
