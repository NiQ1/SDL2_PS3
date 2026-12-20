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

#ifdef SDL_FILESYSTEM_XBOX360

/* Filesystem operations for storage, from SDL 3's Windows ones: the XDK
   has the ANSI Win32 file functions. Paths go through XBOX360_ConvertPath(),
   so '/' works as a separator and relative paths are in game:\. */

#include "SDL_filesystem.h"
#include "../SDL_sysfilesystem.h"
#include "../../core/windows/SDL_windows.h"
#include "../../core/xbox360/SDL_xbox360.h"

/* SDL 3's SDL_TimeFromWindows(): FILETIME counts 100 ns from 1601 */
static SDL_Time SDL_TimeFromWindows(Uint32 dwLowDateTime, Uint32 dwHighDateTime)
{
    const Sint64 ticks = (Sint64)((((Uint64)dwHighDateTime) << 32) | dwLowDateTime);
    const Sint64 unix_epoch = 116444736000000000; /* in 100 ns, from 1601 */

    return (ticks - unix_epoch) * 100;
}

/* The system's path, without separators at the end except a drive's
   ("game:\"), which the system needs */
static char *XBOX360_SystemPath(const char *path)
{
    char *result = XBOX360_ConvertPath(path);
    size_t len;

    if (!result) {
        return NULL;
    }
    len = SDL_strlen(result);
    while (len > 1 && result[len - 1] == '\\' && result[len - 2] != ':') {
        result[--len] = '\0';
    }
    if (len > 0 && result[len - 1] == ':') {
        /* "game:" is "game:\" */
        char *root = NULL;
        SDL_asprintf(&root, "%s\\", result);
        SDL_free(result);
        result = root;
        if (!result) {
            SDL_OutOfMemory();
        }
    }
    return result;
}

static SDL_bool XBOX360_IsDirectory(const char *syspath)
{
    WIN32_FILE_ATTRIBUTE_DATA info;
    return (GetFileAttributesEx(syspath, GetFileExInfoStandard, &info) && (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) ? SDL_TRUE : SDL_FALSE;
}

SDL_bool SDL_SYS_EnumerateDirectory(const char *path, SDL_EnumerateDirectoryCallback cb, void *userdata)
{
    SDL_EnumerationResult result = SDL_ENUM_CONTINUE;
    char *syspath = XBOX360_SystemPath(path);
    char *pattern = NULL;
    char *dirname = NULL;
    const size_t pathlen = SDL_strlen(path);
    WIN32_FIND_DATA ent;
    HANDLE dir;

    if (!syspath) {
        return SDL_FALSE;
    }
    /* Everything in it: "dir\*" */
    if (SDL_asprintf(&pattern, "%s%s*", syspath, (syspath[SDL_strlen(syspath) - 1] == '\\') ? "" : "\\") < 0) {
        SDL_free(syspath);
        SDL_OutOfMemory();
        return SDL_FALSE;
    }
    /* The callback gets the path as it was given, with a separator */
    if (SDL_asprintf(&dirname, "%s%s", path, (pathlen == 0 || path[pathlen - 1] == '/' || path[pathlen - 1] == '\\') ? "" : "/") < 0) {
        SDL_free(pattern);
        SDL_free(syspath);
        SDL_OutOfMemory();
        return SDL_FALSE;
    }

    dir = FindFirstFile(pattern, &ent);
    if (dir == INVALID_HANDLE_VALUE) {
        /* An empty directory has no entries at all */
        SDL_bool empty = XBOX360_IsDirectory(syspath);
        if (!empty) {
            WIN_SetError("Failed to enumerate directory");
        }
        SDL_free(dirname);
        SDL_free(pattern);
        SDL_free(syspath);
        return empty;
    }

    do {
        const char *fn = ent.cFileName;
        if (fn[0] == '.' && (fn[1] == '\0' || (fn[1] == '.' && fn[2] == '\0'))) {
            continue; /* ignore "." and "..", if any */
        }
        result = cb(userdata, dirname, fn);
    } while ((result == SDL_ENUM_CONTINUE) && FindNextFile(dir, &ent));

    FindClose(dir);
    SDL_free(dirname);
    SDL_free(pattern);
    SDL_free(syspath);
    return (result != SDL_ENUM_FAILURE) ? SDL_TRUE : SDL_FALSE;
}

SDL_bool SDL_SYS_RemovePath(const char *path)
{
    char *syspath = XBOX360_SystemPath(path);
    WIN32_FILE_ATTRIBUTE_DATA info;
    BOOL rc;

    if (!syspath) {
        return SDL_FALSE;
    }
    if (!GetFileAttributesEx(syspath, GetFileExInfoStandard, &info)) {
        SDL_free(syspath);
        if (GetLastError() == ERROR_FILE_NOT_FOUND) {
            /* ERROR_PATH_NOT_FOUND means a parent dir is missing, and we consider that an error. */
            return SDL_TRUE;  /* thing is already gone, call it a success. */
        }
        WIN_SetError("Couldn't get path's attributes");
        return SDL_FALSE;
    }
    rc = (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? RemoveDirectory(syspath) : DeleteFile(syspath);
    SDL_free(syspath);
    if (!rc) {
        WIN_SetError("Couldn't remove path");
        return SDL_FALSE;
    }
    return SDL_TRUE;
}

SDL_bool SDL_SYS_RenamePath(const char *oldpath, const char *newpath)
{
    char *sysold = XBOX360_SystemPath(oldpath);
    char *sysnew = XBOX360_SystemPath(newpath);
    BOOL rc = FALSE;

    if (sysold && sysnew) {
        rc = MoveFileEx(sysold, sysnew, MOVEFILE_REPLACE_EXISTING);
        if (!rc) {
            WIN_SetError("Couldn't rename path");
        }
    }
    SDL_free(sysnew);
    SDL_free(sysold);
    return rc ? SDL_TRUE : SDL_FALSE;
}

SDL_bool SDL_SYS_CopyFile(const char *oldpath, const char *newpath)
{
    char *sysold = XBOX360_SystemPath(oldpath);
    char *sysnew = XBOX360_SystemPath(newpath);
    BOOL rc = FALSE;

    if (sysold && sysnew) {
        rc = CopyFile(sysold, sysnew, FALSE);
        if (!rc) {
            WIN_SetError("Couldn't copy path");
        }
    }
    SDL_free(sysnew);
    SDL_free(sysold);
    return rc ? SDL_TRUE : SDL_FALSE;
}

SDL_bool SDL_SYS_CreateDirectory(const char *path)
{
    char *syspath = XBOX360_SystemPath(path);
    BOOL rc;

    if (!syspath) {
        return SDL_FALSE;
    }
    rc = CreateDirectory(syspath, NULL);
    if (!rc && GetLastError() == ERROR_ALREADY_EXISTS && XBOX360_IsDirectory(syspath)) {
        rc = TRUE;  /* exists and is already a directory: cool. */
    }
    if (!rc) {
        WIN_SetError("Couldn't create directory");
    }
    SDL_free(syspath);
    return rc ? SDL_TRUE : SDL_FALSE;
}

SDL_bool SDL_SYS_GetPathInfo(const char *path, SDL_PathInfo *info)
{
    char *syspath = XBOX360_SystemPath(path);
    WIN32_FILE_ATTRIBUTE_DATA winstat;
    BOOL rc;

    if (!syspath) {
        return SDL_FALSE;
    }
    rc = GetFileAttributesEx(syspath, GetFileExInfoStandard, &winstat);
    SDL_free(syspath);
    if (!rc) {
        WIN_SetError("Can't stat");
        return SDL_FALSE;
    }

    if (winstat.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
        info->type = SDL_PATHTYPE_DIRECTORY;
        info->size = 0;
    } else {
        info->type = SDL_PATHTYPE_FILE;
        info->size = ((((Uint64) winstat.nFileSizeHigh) << 32) | winstat.nFileSizeLow);
    }

    info->create_time = SDL_TimeFromWindows(winstat.ftCreationTime.dwLowDateTime, winstat.ftCreationTime.dwHighDateTime);
    info->modify_time = SDL_TimeFromWindows(winstat.ftLastWriteTime.dwLowDateTime, winstat.ftLastWriteTime.dwHighDateTime);
    info->access_time = SDL_TimeFromWindows(winstat.ftLastAccessTime.dwLowDateTime, winstat.ftLastAccessTime.dwHighDateTime);

    return SDL_TRUE;
}

/* There's no current directory: relative paths are in the game's folder */
char *SDL_SYS_GetCurrentDirectory(void)
{
    char *result = SDL_strdup("game:\\");
    if (!result) {
        SDL_OutOfMemory();
    }
    return result;
}

#endif /* SDL_FILESYSTEM_XBOX360 */

/* vi: set ts=4 sw=4 expandtab: */
