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

#include "../../SDL_internal.h"

#include "../SDL_sysfilesystem.h"

#if defined(SDL_FSOPS_WINDOWS)

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */
/* System dependent filesystem routines, from SDL 3 */

#include "../../core/windows/SDL_windows.h"

#ifndef COPY_FILE_NO_BUFFERING
#define COPY_FILE_NO_BUFFERING 0x00001000
#endif

/* SDL 3's SDL_TimeFromWindows(): FILETIME counts 100 ns from 1601 */
static SDL_Time SDL_TimeFromWindows(Uint32 dwLowDateTime, Uint32 dwHighDateTime)
{
    const Sint64 ticks = (Sint64)((((Uint64)dwHighDateTime) << 32) | dwLowDateTime);
    const Sint64 unix_epoch = 116444736000000000; /* in 100 ns, from 1601 */

    return (ticks - unix_epoch) * 100;
}

SDL_bool SDL_SYS_EnumerateDirectory(const char *path, SDL_EnumerateDirectoryCallback cb, void *userdata)
{
    SDL_EnumerationResult result = SDL_ENUM_CONTINUE;
    if (*path == '\0') {  /* if empty (completely at the root), we need to enumerate drive letters. */
        const DWORD drives = GetLogicalDrives();
        char name[4];
        int i;

        name[0] = 0;
        name[1] = ':';
        name[2] = '\\';
        name[3] = '\0';
        for (i = 'A'; (result == SDL_ENUM_CONTINUE) && (i <= 'Z'); i++) {
            if (drives & (1 << (i - 'A'))) {
                name[0] = (char) i;
                result = cb(userdata, "", name);
            }
        }
    } else {
        /* you need a wildcard to enumerate through FindFirstFileEx(), but the wildcard is only checked in the
           filename element at the end of the path string, so always tack on a "\\*" to get everything, and
           also prevent any wildcards inserted by the app from being respected. */
        char *pattern = NULL;
        int patternlen = SDL_asprintf(&pattern, "%s\\\\", path);  /* we'll replace that second '\\' in the trimdown. */
        WCHAR *wpattern;
        WIN32_FIND_DATAW entw;
        HANDLE dir;

        if ((patternlen == -1) || (!pattern)) {
            return SDL_FALSE;
        }

        /* trim down to a single path separator at the end, in case the caller added one or more. */
        patternlen--;
        while ((patternlen > 0) && ((pattern[patternlen] == '\\') || (pattern[patternlen] == '/'))) {
            pattern[patternlen--] ='\0';
        }
        pattern[++patternlen] = '\\';
        pattern[++patternlen] = '*';
        pattern[++patternlen] = '\0';

        wpattern = WIN_UTF8ToStringW(pattern);
        if (!wpattern) {
            SDL_free(pattern);
            return SDL_FALSE;
        }

        pattern[--patternlen] = '\0';  /* chop off the '*' so we just have the dirname with a path separator. */

        dir = FindFirstFileExW(wpattern, FindExInfoStandard, &entw, FindExSearchNameMatch, NULL, 0);
        SDL_free(wpattern);
        if (dir == INVALID_HANDLE_VALUE) {
            SDL_free(pattern);
            WIN_SetError("Failed to enumerate directory");
            return SDL_FALSE;
        }

        do {
            const WCHAR *fn = entw.cFileName;
            char *utf8fn;

            if (fn[0] == '.') {  /* ignore "." and ".." */
                if ((fn[1] == '\0') || ((fn[1] == '.') && (fn[2] == '\0'))) {
                    continue;
                }
            }

            utf8fn = WIN_StringToUTF8W(fn);
            if (!utf8fn) {
                result = SDL_ENUM_FAILURE;
            } else {
                result = cb(userdata, pattern, utf8fn);
                SDL_free(utf8fn);
            }
        } while ((result == SDL_ENUM_CONTINUE) && (FindNextFileW(dir, &entw) != 0));

        FindClose(dir);
        SDL_free(pattern);
    }

    return (result != SDL_ENUM_FAILURE) ? SDL_TRUE : SDL_FALSE;
}

SDL_bool SDL_SYS_RemovePath(const char *path)
{
    WCHAR *wpath = WIN_UTF8ToStringW(path);
    WIN32_FILE_ATTRIBUTE_DATA info;
    int isdir;
    BOOL rc;

    if (!wpath) {
        return SDL_FALSE;
    }

    if (!GetFileAttributesExW(wpath, GetFileExInfoStandard, &info)) {
        SDL_free(wpath);
        if (GetLastError() == ERROR_FILE_NOT_FOUND) {
            /* Note that ERROR_PATH_NOT_FOUND means a parent dir is missing, and we consider that an error. */
            return SDL_TRUE;  /* thing is already gone, call it a success. */
        }
        WIN_SetError("Couldn't get path's attributes");
        return SDL_FALSE;
    }

    isdir = (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
    rc = isdir ? RemoveDirectoryW(wpath) : DeleteFileW(wpath);
    SDL_free(wpath);
    if (!rc) {
        WIN_SetError("Couldn't remove path");
        return SDL_FALSE;
    }
    return SDL_TRUE;
}

SDL_bool SDL_SYS_RenamePath(const char *oldpath, const char *newpath)
{
    WCHAR *woldpath = WIN_UTF8ToStringW(oldpath);
    WCHAR *wnewpath;
    BOOL rc;

    if (!woldpath) {
        return SDL_FALSE;
    }

    wnewpath = WIN_UTF8ToStringW(newpath);
    if (!wnewpath) {
        SDL_free(woldpath);
        return SDL_FALSE;
    }

    rc = MoveFileExW(woldpath, wnewpath, MOVEFILE_REPLACE_EXISTING);
    SDL_free(wnewpath);
    SDL_free(woldpath);
    if (!rc) {
        WIN_SetError("Couldn't rename path");
        return SDL_FALSE;
    }
    return SDL_TRUE;
}

SDL_bool SDL_SYS_CopyFile(const char *oldpath, const char *newpath)
{
    WCHAR *woldpath = WIN_UTF8ToStringW(oldpath);
    WCHAR *wnewpath;
    BOOL rc;

    if (!woldpath) {
        return SDL_FALSE;
    }

    wnewpath = WIN_UTF8ToStringW(newpath);
    if (!wnewpath) {
        SDL_free(woldpath);
        return SDL_FALSE;
    }

    rc = CopyFileExW(woldpath, wnewpath, NULL, NULL, NULL, COPY_FILE_ALLOW_DECRYPTED_DESTINATION|COPY_FILE_NO_BUFFERING);
    SDL_free(wnewpath);
    SDL_free(woldpath);
    if (!rc) {
        WIN_SetError("Couldn't copy path");
        return SDL_FALSE;
    }
    return SDL_TRUE;
}

SDL_bool SDL_SYS_CreateDirectory(const char *path)
{
    WCHAR *wpath = WIN_UTF8ToStringW(path);
    DWORD rc;

    if (!wpath) {
        return SDL_FALSE;
    }

    rc = CreateDirectoryW(wpath, NULL);
    if (!rc && (GetLastError() == ERROR_ALREADY_EXISTS)) {
        WIN32_FILE_ATTRIBUTE_DATA winstat;
        if (GetFileAttributesExW(wpath, GetFileExInfoStandard, &winstat)) {
            if (winstat.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                rc = 1;  /* exists and is already a directory: cool. */
            }
        }
    }

    SDL_free(wpath);
    if (!rc) {
        WIN_SetError("Couldn't create directory");
        return SDL_FALSE;
    }
    return SDL_TRUE;
}

SDL_bool SDL_SYS_GetPathInfo(const char *path, SDL_PathInfo *info)
{
    WCHAR *wpath = WIN_UTF8ToStringW(path);
    WIN32_FILE_ATTRIBUTE_DATA winstat;
    BOOL rc;

    if (!wpath) {
        return SDL_FALSE;
    }

    rc = GetFileAttributesExW(wpath, GetFileExInfoStandard, &winstat);
    SDL_free(wpath);
    if (!rc) {
        WIN_SetError("Can't stat");
        return SDL_FALSE;
    }

    if (winstat.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
        info->type = SDL_PATHTYPE_DIRECTORY;
        info->size = 0;
    } else if (winstat.dwFileAttributes & (FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_DEVICE)) {
        info->type = SDL_PATHTYPE_OTHER;
        info->size = ((((Uint64) winstat.nFileSizeHigh) << 32) | winstat.nFileSizeLow);
    } else {
        info->type = SDL_PATHTYPE_FILE;
        info->size = ((((Uint64) winstat.nFileSizeHigh) << 32) | winstat.nFileSizeLow);
    }

    info->create_time = SDL_TimeFromWindows(winstat.ftCreationTime.dwLowDateTime, winstat.ftCreationTime.dwHighDateTime);
    info->modify_time = SDL_TimeFromWindows(winstat.ftLastWriteTime.dwLowDateTime, winstat.ftLastWriteTime.dwHighDateTime);
    info->access_time = SDL_TimeFromWindows(winstat.ftLastAccessTime.dwLowDateTime, winstat.ftLastAccessTime.dwHighDateTime);

    return SDL_TRUE;
}

/* From SDL 3's src/filesystem/windows/SDL_sysfilesystem.c */
char *SDL_SYS_GetCurrentDirectory(void)
{
    WCHAR *wstr = NULL;
    DWORD buflen = 0;
    char *result;
    size_t len;

    for (;;) {
        const DWORD bw = GetCurrentDirectoryW(buflen, wstr);
        void *ptr;

        if (bw == 0) {
            SDL_free(wstr);
            WIN_SetError("GetCurrentDirectoryW failed");
            return NULL;
        } else if (bw < buflen) {  /* we got it! */
            /* make sure there's a path separator at the end. */
            SDL_assert(bw < (buflen + 2));
            if ((bw == 0) || (wstr[bw-1] != '\\')) {
                wstr[bw] = '\\';
                wstr[bw + 1] = '\0';
            }
            break;
        }

        ptr = SDL_realloc(wstr, (bw + 1) * sizeof (WCHAR));
        if (!ptr) {
            SDL_free(wstr);
            SDL_OutOfMemory();
            return NULL;
        }
        wstr = (WCHAR *) ptr;
        buflen = bw;
    }

    result = WIN_StringToUTF8W(wstr);
    SDL_free(wstr);
    if (result) {
        /* storage uses '/' separators */
        for (len = 0; result[len]; ++len) {
            if (result[len] == '\\') {
                result[len] = '/';
            }
        }
    }
    return result;
}

#endif /* SDL_FSOPS_WINDOWS */

/* vi: set ts=4 sw=4 expandtab: */
