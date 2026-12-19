/*
  Simple DirectMedia Layer
  Copyright (C) 1997-2026 Sam Lantinga <slouken@libsdl.org>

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

#ifndef SDL_sysfilesystem_h_
#define SDL_sysfilesystem_h_

/* The filesystem operations from SDL 3, which SDL 2 uses for storage */

#include "SDL_storage.h"

/* Which implementation of them the platform uses: the POSIX one, the Windows
   one, the dummy one, or, for a platform whose project builds its own, none
   of these */
#if !defined(SDL_FSOPS_POSIX) && !defined(SDL_FSOPS_WINDOWS) && !defined(SDL_FSOPS_DUMMY)
#if defined(SDL_FILESYSTEM_WINDOWS)
#define SDL_FSOPS_WINDOWS 1
#elif defined(SDL_FILESYSTEM_UNIX) || defined(SDL_FILESYSTEM_COCOA) || defined(SDL_FILESYSTEM_ANDROID) || \
    defined(SDL_FILESYSTEM_EMSCRIPTEN) || defined(SDL_FILESYSTEM_HAIKU) || defined(SDL_FILESYSTEM_RISCOS)
#define SDL_FSOPS_POSIX 1
#else
#define SDL_FSOPS_DUMMY 1
#endif
#endif

/* Implemented by each platform. They return SDL_FALSE and set the error on
   failure. */
extern SDL_bool SDL_SYS_EnumerateDirectory(const char *path, SDL_EnumerateDirectoryCallback cb, void *userdata);
extern SDL_bool SDL_SYS_RemovePath(const char *path);
extern SDL_bool SDL_SYS_RenamePath(const char *oldpath, const char *newpath);
extern SDL_bool SDL_SYS_CopyFile(const char *oldpath, const char *newpath);
extern SDL_bool SDL_SYS_CreateDirectory(const char *path);
extern SDL_bool SDL_SYS_GetPathInfo(const char *path, SDL_PathInfo *info);
/* Returns a string to SDL_free(), ending with a path separator */
extern char *SDL_SYS_GetCurrentDirectory(void);

/* SDL 3's public filesystem functions, internal in SDL 2 */
extern SDL_bool SDL_RemovePath(const char *path);
extern SDL_bool SDL_RenamePath(const char *oldpath, const char *newpath);
extern SDL_bool SDL_CopyFile(const char *oldpath, const char *newpath);
extern SDL_bool SDL_CreateDirectory(const char *path);
extern SDL_bool SDL_EnumerateDirectory(const char *path, SDL_EnumerateDirectoryCallback callback, void *userdata);
extern SDL_bool SDL_GetPathInfo(const char *path, SDL_PathInfo *info);
extern char *SDL_GetCurrentDirectory(void);

typedef SDL_bool (*SDL_GlobEnumeratorFunc)(const char *path, SDL_EnumerateDirectoryCallback cb, void *cbuserdata, void *userdata);
typedef SDL_bool (*SDL_GlobGetPathInfoFunc)(const char *path, SDL_PathInfo *info, void *userdata);
extern char **SDL_InternalGlobDirectory(const char *path, const char *pattern, SDL_GlobFlags flags, int *count, SDL_GlobEnumeratorFunc enumerator, SDL_GlobGetPathInfoFunc getpathinfo, void *userdata);

/* Nanoseconds from seconds */
#define SDL_SECONDS_TO_NS(S) (((Uint64)(S)) * 1000000000)

#endif /* SDL_sysfilesystem_h_ */

/* vi: set ts=4 sw=4 expandtab: */
