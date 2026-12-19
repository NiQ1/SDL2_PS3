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

#ifdef SDL_FILESYSTEM_PS3

/* Filesystem operations for storage, from SDL 3's POSIX ones. The PS3's
   libc has most of POSIX, but remove() doesn't remove directories, the
   stat() mode has no S_ISDIR() and so on, and there's no current
   directory: relative paths are relative to the base path. */

#include "SDL_filesystem.h"
#include "SDL_rwops.h"
#include "../SDL_sysfilesystem.h"

#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <sys/fs_external.h>

#define PS3_IS_DIR(mode) (((mode) & CELL_FS_S_IFMT) == CELL_FS_S_IFDIR)
#define PS3_IS_FILE(mode) (((mode) & CELL_FS_S_IFMT) == CELL_FS_S_IFREG)

SDL_bool SDL_SYS_EnumerateDirectory(const char *path, SDL_EnumerateDirectoryCallback cb, void *userdata)
{
    char *pathwithsep = NULL;
    int pathwithseplen;
    DIR *dir;
    SDL_EnumerationResult result = SDL_ENUM_CONTINUE;
    struct dirent *ent;

    pathwithseplen = SDL_asprintf(&pathwithsep, "%s%s", path, *path ? "/" : "");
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
        result = cb(userdata, pathwithsep, name);
    }

    closedir(dir);

    SDL_free(pathwithsep);

    return (result != SDL_ENUM_FAILURE) ? SDL_TRUE : SDL_FALSE;
}

SDL_bool SDL_SYS_RemovePath(const char *path)
{
    struct stat statbuf;
    int rc;

    if (stat(path, &statbuf) < 0) {
        /* It's already gone, this is a success */
        return SDL_TRUE;
    }
    rc = PS3_IS_DIR(statbuf.st_mode) ? rmdir(path) : unlink(path);
    if (rc < 0) {
        SDL_SetError("Can't remove path: %s", strerror(errno));
        return SDL_FALSE;
    }
    return SDL_TRUE;
}

SDL_bool SDL_SYS_RenamePath(const char *oldpath, const char *newpath)
{
    struct stat statbuf;

    /* Like POSIX rename(), a file replaces a file */
    if (stat(oldpath, &statbuf) == 0 && PS3_IS_FILE(statbuf.st_mode) &&
        stat(newpath, &statbuf) == 0 && PS3_IS_FILE(statbuf.st_mode)) {
        unlink(newpath);
    }
    if (rename(oldpath, newpath) < 0) {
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
    const size_t maxlen = 65536;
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
    struct stat statbuf;

    if (mkdir(path, 0777) < 0) {
        const int origerrno = errno;
        if ((stat(path, &statbuf) == 0) && PS3_IS_DIR(statbuf.st_mode)) {
            return SDL_TRUE;  /* it already exists and it's a directory, consider it success. */
        }
        SDL_SetError("Can't create directory: %s", strerror(origerrno));
        return SDL_FALSE;
    }
    return SDL_TRUE;
}

SDL_bool SDL_SYS_GetPathInfo(const char *path, SDL_PathInfo *info)
{
    struct stat statbuf;

    if (stat(path, &statbuf) < 0) {
        SDL_SetError("Can't stat: %s", strerror(errno));
        return SDL_FALSE;
    } else if (PS3_IS_FILE(statbuf.st_mode)) {
        info->type = SDL_PATHTYPE_FILE;
        info->size = (Uint64) statbuf.st_size;
    } else if (PS3_IS_DIR(statbuf.st_mode)) {
        info->type = SDL_PATHTYPE_DIRECTORY;
        info->size = 0;
    } else {
        info->type = SDL_PATHTYPE_OTHER;
        info->size = (Uint64) statbuf.st_size;
    }

    info->create_time = (SDL_Time)SDL_SECONDS_TO_NS(statbuf.st_ctime);
    info->modify_time = (SDL_Time)SDL_SECONDS_TO_NS(statbuf.st_mtime);
    info->access_time = (SDL_Time)SDL_SECONDS_TO_NS(statbuf.st_atime);
    return SDL_TRUE;
}

char *SDL_SYS_GetCurrentDirectory(void)
{
    /* Already ends with a separator */
    return SDL_GetBasePath();
}

#endif /* SDL_FILESYSTEM_PS3 */

/* vi: set ts=4 sw=4 expandtab: */
