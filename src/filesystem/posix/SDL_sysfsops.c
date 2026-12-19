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

#if defined(SDL_FSOPS_POSIX)

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */
/* System dependent filesystem routines, from SDL 3 */

#include "SDL_filesystem.h"
#include "SDL_rwops.h"
#include "SDL_system.h"

#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__ANDROID__) || defined(__IPHONEOS__)
/* A relative path is relative to the app's storage, as in SDL 3 */
static char *SDL_SYS_AbsolutePath(const char *path)
{
    char *apath = NULL;
#ifdef __ANDROID__
    SDL_asprintf(&apath, "%s/%s", SDL_AndroidGetInternalStoragePath(), path);
#else
    char *base = SDL_GetPrefPath("", "");
    if (!base) {
        return NULL;
    }

    SDL_asprintf(&apath, "%s%s", base, path);
    SDL_free(base);
#endif
    return apath;
}
#endif

SDL_bool SDL_SYS_EnumerateDirectory(const char *path, SDL_EnumerateDirectoryCallback cb, void *userdata)
{
    char *apath = NULL;  /* absolute path (for Android, iOS, etc). Overrides `path`. */
    char *pathwithsep = NULL;
    int pathwithseplen;
    size_t extralen;
    DIR *dir;
    SDL_EnumerationResult result = SDL_ENUM_CONTINUE;
    struct dirent *ent;

#if defined(__ANDROID__) || defined(__IPHONEOS__)
    if (*path != '/') {
        apath = SDL_SYS_AbsolutePath(path);
        if (!apath) {
            return SDL_FALSE;
        }
    }
#endif

    pathwithseplen = SDL_asprintf(&pathwithsep, "%s%s", apath ? apath : path, (apath ? *apath : *path) ? "/" : "");
    extralen = apath ? (SDL_strlen(apath) - SDL_strlen(path)) : 0;
    SDL_free(apath);
    if ((pathwithseplen == -1) || (!pathwithsep)) {
        return SDL_FALSE;
    }

    /* trim down to a single path separator at the end, in case the caller added one or more. */
    pathwithseplen--;
    while ((pathwithseplen > 0) && (pathwithsep[pathwithseplen - 1] == '/')) {
        pathwithsep[pathwithseplen--] = '\0';
    }

    dir = opendir(pathwithsep);
    if (!dir) {
        SDL_SetError("Can't open directory: %s", strerror(errno));
        SDL_free(pathwithsep);
        return SDL_FALSE;
    }

    while ((result == SDL_ENUM_CONTINUE) && ((ent = readdir(dir)) != NULL)) {
        const char *name = ent->d_name;
        if ((SDL_strcmp(name, ".") == 0) || (SDL_strcmp(name, "..") == 0)) {
            continue;
        }
        result = cb(userdata, pathwithsep + extralen, name);
    }

    closedir(dir);

    SDL_free(pathwithsep);

    return (result != SDL_ENUM_FAILURE) ? SDL_TRUE : SDL_FALSE;
}

SDL_bool SDL_SYS_RemovePath(const char *path)
{
    int rc;

#if defined(__ANDROID__) || defined(__IPHONEOS__)
    if (*path == '/') {
        rc = remove(path);
    } else {
        char *apath = SDL_SYS_AbsolutePath(path);
        if (!apath) {
            return SDL_FALSE;
        }
        rc = remove(apath);
        SDL_free(apath);
    }
#else
    rc = remove(path);
#endif
    if (rc < 0) {
        if (errno == ENOENT) {
            /* It's already gone, this is a success */
            return SDL_TRUE;
        }
        SDL_SetError("Can't remove path: %s", strerror(errno));
        return SDL_FALSE;
    }
    return SDL_TRUE;
}

SDL_bool SDL_SYS_RenamePath(const char *oldpath, const char *newpath)
{
    int rc;

#if defined(__ANDROID__) || defined(__IPHONEOS__)
    char *aoldpath = NULL;
    char *anewpath = NULL;
    if (*oldpath != '/') {
        aoldpath = SDL_SYS_AbsolutePath(oldpath);
        if (!aoldpath) {
            return SDL_FALSE;
        }
        oldpath = aoldpath;
    }
    if (*newpath != '/') {
        anewpath = SDL_SYS_AbsolutePath(newpath);
        if (!anewpath) {
            SDL_free(aoldpath);
            return SDL_FALSE;
        }
        newpath = anewpath;
    }
    rc = rename(oldpath, newpath);
    SDL_free(aoldpath);
    SDL_free(anewpath);
#else
    rc = rename(oldpath, newpath);
#endif
    if (rc < 0) {
        SDL_SetError("Can't rename path: %s", strerror(errno));
        return SDL_FALSE;
    }
    return SDL_TRUE;
}

SDL_bool SDL_SYS_CopyFile(const char *oldpath, const char *newpath)
{
    char *buffer = NULL;
    SDL_RWops *input = NULL;
    SDL_RWops *output = NULL;
    const size_t maxlen = 4096;
    size_t len;
    SDL_bool result = SDL_FALSE;

    input = SDL_RWFromFile(oldpath, "rb");
    if (!input) {
        goto done;
    }

    output = SDL_RWFromFile(newpath, "wb");
    if (!output) {
        goto done;
    }

    buffer = (char *)SDL_malloc(maxlen);
    if (!buffer) {
        SDL_OutOfMemory();
        goto done;
    }

    /* SDL 2 can't tell the end of a file from a read error, unlike SDL 3 */
    while ((len = SDL_RWread(input, buffer, 1, maxlen)) > 0) {
        if (SDL_RWwrite(output, buffer, 1, len) < len) {
            goto done;
        }
    }

    SDL_RWclose(input);
    input = NULL;

    result = (SDL_RWclose(output) == 0) ? SDL_TRUE : SDL_FALSE;
    output = NULL;  /* it's gone, even if it failed. */

done:
    if (output) {
        SDL_RWclose(output);
    }
    if (input) {
        SDL_RWclose(input);
    }
    SDL_free(buffer);

    return result;
}

SDL_bool SDL_SYS_CreateDirectory(const char *path)
{
    int rc;
    const char *mkdir_path = path;
    char *apath = NULL;

#if defined(__ANDROID__) || defined(__IPHONEOS__)
    if (*path != '/') {
        apath = SDL_SYS_AbsolutePath(path);
        if (!apath) {
            return SDL_FALSE;
        }
        mkdir_path = apath;
    }
#endif
    rc = mkdir(mkdir_path, 0770);
    if (rc < 0) {
        const int origerrno = errno;
        if (origerrno == EEXIST) {
            struct stat statbuf;
            if ((stat(mkdir_path, &statbuf) == 0) && (S_ISDIR(statbuf.st_mode))) {
                SDL_free(apath);
                return SDL_TRUE;  /* it already exists and it's a directory, consider it success. */
            }
        }
        SDL_free(apath);
        SDL_SetError("Can't create directory: %s", strerror(origerrno));
        return SDL_FALSE;
    }
    SDL_free(apath);
    return SDL_TRUE;
}

SDL_bool SDL_SYS_GetPathInfo(const char *path, SDL_PathInfo *info)
{
    struct stat statbuf;
    int rc;

#if defined(__ANDROID__)
    if (*path == '/') {
        rc = stat(path, &statbuf);
    } else {
        char *apath = SDL_SYS_AbsolutePath(path);
        if (!apath) {
            return SDL_FALSE;
        }
        rc = stat(apath, &statbuf);
        SDL_free(apath);
    }
#elif defined(__IPHONEOS__)
    if (*path == '/') {
        rc = stat(path, &statbuf);
    } else {
        char *apath = SDL_SYS_AbsolutePath(path);
        if (!apath) {
            return SDL_FALSE;
        }
        rc = stat(apath, &statbuf);
        SDL_free(apath);

        if (rc < 0) {
            rc = stat(path, &statbuf);
        }
    }
#else
    rc = stat(path, &statbuf);
#endif
    if (rc < 0) {
        SDL_SetError("Can't stat: %s", strerror(errno));
        return SDL_FALSE;
    } else if (S_ISREG(statbuf.st_mode)) {
        info->type = SDL_PATHTYPE_FILE;
        info->size = (Uint64) statbuf.st_size;
    } else if (S_ISDIR(statbuf.st_mode)) {
        info->type = SDL_PATHTYPE_DIRECTORY;
        info->size = 0;
    } else {
        info->type = SDL_PATHTYPE_OTHER;
        info->size = (Uint64) statbuf.st_size;
    }

#if defined(__APPLE__)
    /* Apple platform stat structs use 'st_*timespec' naming. */
    info->create_time = (SDL_Time)SDL_SECONDS_TO_NS(statbuf.st_ctimespec.tv_sec) + statbuf.st_ctimespec.tv_nsec;
    info->modify_time = (SDL_Time)SDL_SECONDS_TO_NS(statbuf.st_mtimespec.tv_sec) + statbuf.st_mtimespec.tv_nsec;
    info->access_time = (SDL_Time)SDL_SECONDS_TO_NS(statbuf.st_atimespec.tv_sec) + statbuf.st_atimespec.tv_nsec;
#else
    /* SDL 3 uses the nanoseconds of POSIX.1-2008 where its build finds them */
    info->create_time = (SDL_Time)SDL_SECONDS_TO_NS(statbuf.st_ctime);
    info->modify_time = (SDL_Time)SDL_SECONDS_TO_NS(statbuf.st_mtime);
    info->access_time = (SDL_Time)SDL_SECONDS_TO_NS(statbuf.st_atime);
#endif
    return SDL_TRUE;
}

/* Note that this is actually part of filesystem, not fsops, but everything that uses posix fsops uses this implementation, even with separate filesystem code. */
char *SDL_SYS_GetCurrentDirectory(void)
{
    size_t buflen = 64;
    char *buf = NULL;

    for (;;) {
        void *ptr = SDL_realloc(buf, buflen);
        if (!ptr) {
            SDL_free(buf);
            SDL_OutOfMemory();
            return NULL;
        }
        buf = (char *) ptr;

        if (getcwd(buf, buflen-1) != NULL) {
            break;  /* we got it! */
        }

        if (errno == ERANGE) {
            buflen *= 2;  /* try again with a bigger buffer. */
            continue;
        }

        SDL_free(buf);
        SDL_SetError("getcwd failed: %s", strerror(errno));
        return NULL;
    }

    /* make sure there's a path separator at the end. */
    SDL_assert(SDL_strlen(buf) < (buflen + 2));
    buflen = SDL_strlen(buf);
    if ((buflen == 0) || (buf[buflen-1] != '/')) {
        buf[buflen] = '/';
        buf[buflen + 1] = '\0';
    }

    return buf;
}

#endif /* SDL_FSOPS_POSIX */

/* vi: set ts=4 sw=4 expandtab: */
