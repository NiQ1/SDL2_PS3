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

/* SDL 3's generic storage, from its src/storage/generic/SDL_genericstorage.c,
   with slots added: a slot is a folder in the user storage */

#include "SDL_filesystem.h"
#include "SDL_rwops.h"
#include "../SDL_sysstorage.h"
#include "../../filesystem/SDL_sysfilesystem.h"

static char *GENERIC_INTERNAL_CreateFullPath(const char *base, const char *relative)
{
    const char *rel = relative;
    char *result = NULL;

#ifdef __ANDROID__
    if (rel) {
        /* Removes any leading slash */
        if (rel[0] == '/' || rel[0] == '\\') {
            rel += 1;
        }
    }
#endif

    SDL_asprintf(&result, "%s%s", base ? base : "", rel ? rel : "");
    return result;
}

static SDL_bool SDLCALL GENERIC_CloseStorage(void *userdata)
{
    SDL_free(userdata);
    return SDL_TRUE;
}

typedef struct GenericEnumerateData
{
    size_t base_len;
    SDL_EnumerateDirectoryCallback real_callback;
    void *real_userdata;
} GenericEnumerateData;

static SDL_EnumerationResult SDLCALL GENERIC_EnumerateDirectory(void *userdata, const char *dirname, const char *fname)
{
    /* SDL_EnumerateDirectory will return the full path, so for Storage we
       can take the base directory and add its length to the dirname string,
       effectively trimming the root without having to strdup anything. */
    const GenericEnumerateData *wrap_data = (GenericEnumerateData *)userdata;

    dirname += wrap_data->base_len;  /* skip the base, just return the part inside of the Storage. */

#ifdef SDL_FSOPS_WINDOWS
    {
        char *dirnamecpy = NULL;
        const size_t slen = SDL_strlen(dirname);
        SDL_EnumerationResult retval;
        if (slen && (dirname[slen - 1] == '\\')) {
            dirnamecpy = SDL_strdup(dirname);
            if (!dirnamecpy) {
                return SDL_ENUM_FAILURE;
            }
            dirnamecpy[slen - 1] = '/';  /* storage layer always uses '/' path separators. */
            dirname = dirnamecpy;
        }
        retval = wrap_data->real_callback(wrap_data->real_userdata, dirname, fname);
        SDL_free(dirnamecpy);
        return retval;
    }
#else
    return wrap_data->real_callback(wrap_data->real_userdata, dirname, fname);
#endif
}

static SDL_bool SDLCALL GENERIC_EnumerateStorageDirectory(void *userdata, const char *path, SDL_EnumerateDirectoryCallback callback, void *callback_userdata)
{
    SDL_bool result = SDL_FALSE;
    GenericEnumerateData wrap_data;

    char *fullpath = GENERIC_INTERNAL_CreateFullPath((char *)userdata, path);
    if (fullpath) {
        wrap_data.base_len = userdata ? SDL_strlen((char *)userdata) : 0;
        wrap_data.real_callback = callback;
        wrap_data.real_userdata = callback_userdata;

        result = SDL_EnumerateDirectory(fullpath, GENERIC_EnumerateDirectory, &wrap_data);

        SDL_free(fullpath);
    }
    return result;
}

static SDL_bool SDLCALL GENERIC_GetStoragePathInfo(void *userdata, const char *path, SDL_PathInfo *info)
{
    SDL_bool result = SDL_FALSE;

    char *fullpath = GENERIC_INTERNAL_CreateFullPath((char *)userdata, path);
    if (fullpath) {
        result = SDL_GetPathInfo(fullpath, info);

        SDL_free(fullpath);
    }
    return result;
}

static SDL_bool SDLCALL GENERIC_ReadStorageFile(void *userdata, const char *path, void *destination, Uint64 length)
{
    SDL_bool result = SDL_FALSE;
    char *fullpath;

    if (length > SDL_SIZE_MAX) {
        SDL_SetError("Read size exceeds SDL_SIZE_MAX");
        return SDL_FALSE;
    }

    fullpath = GENERIC_INTERNAL_CreateFullPath((char *)userdata, path);
    if (fullpath) {
        SDL_RWops *stream = SDL_RWFromFile(fullpath, "rb");
        if (stream) {
            /* FIXME: Should SDL_ReadIO use u64 now...? */
            if (SDL_RWread(stream, destination, 1, (size_t)length) == length) {
                result = SDL_TRUE;
            } else {
                SDL_SetError("File length did not exactly match the destination length");
            }
            SDL_RWclose(stream);
        }
        SDL_free(fullpath);
    }
    return result;
}

static SDL_bool SDLCALL GENERIC_WriteStorageFile(void *userdata, const char *path, const void *source, Uint64 length)
{
    /* TODO: Recursively create subdirectories with SDL_CreateDirectory */
    SDL_bool result = SDL_FALSE;
    char *fullpath;

    if (length > SDL_SIZE_MAX) {
        SDL_SetError("Write size exceeds SDL_SIZE_MAX");
        return SDL_FALSE;
    }

    fullpath = GENERIC_INTERNAL_CreateFullPath((char *)userdata, path);
    if (fullpath) {
        SDL_RWops *stream = SDL_RWFromFile(fullpath, "wb");

        if (stream) {
            /* FIXME: Should SDL_WriteIO use u64 now...? */
            if (SDL_RWwrite(stream, source, 1, (size_t)length) == length) {
                result = SDL_TRUE;
            } else {
                SDL_SetError("Resulting file length did not exactly match the source length");
            }
            if (SDL_RWclose(stream) < 0) {
                result = SDL_FALSE;
            }
        }
        SDL_free(fullpath);
    }
    return result;
}

static SDL_bool SDLCALL GENERIC_CreateStorageDirectory(void *userdata, const char *path)
{
    /* TODO: Recursively create subdirectories with SDL_CreateDirectory */
    SDL_bool result = SDL_FALSE;

    char *fullpath = GENERIC_INTERNAL_CreateFullPath((char *)userdata, path);
    if (fullpath) {
        result = SDL_CreateDirectory(fullpath);

        SDL_free(fullpath);
    }
    return result;
}

static SDL_bool SDLCALL GENERIC_RemoveStoragePath(void *userdata, const char *path)
{
    SDL_bool result = SDL_FALSE;

    char *fullpath = GENERIC_INTERNAL_CreateFullPath((char *)userdata, path);
    if (fullpath) {
        result = SDL_RemovePath(fullpath);

        SDL_free(fullpath);
    }
    return result;
}

static SDL_bool SDLCALL GENERIC_RenameStoragePath(void *userdata, const char *oldpath, const char *newpath)
{
    SDL_bool result = SDL_FALSE;

    char *fulloldpath = GENERIC_INTERNAL_CreateFullPath((char *)userdata, oldpath);
    char *fullnewpath = GENERIC_INTERNAL_CreateFullPath((char *)userdata, newpath);
    if (fulloldpath && fullnewpath) {
        result = SDL_RenamePath(fulloldpath, fullnewpath);
    }
    SDL_free(fulloldpath);
    SDL_free(fullnewpath);

    return result;
}

static SDL_bool SDLCALL GENERIC_CopyStorageFile(void *userdata, const char *oldpath, const char *newpath)
{
    SDL_bool result = SDL_FALSE;

    char *fulloldpath = GENERIC_INTERNAL_CreateFullPath((char *)userdata, oldpath);
    char *fullnewpath = GENERIC_INTERNAL_CreateFullPath((char *)userdata, newpath);
    if (fulloldpath && fullnewpath) {
        result = SDL_CopyFile(fulloldpath, fullnewpath);
    }
    SDL_free(fulloldpath);
    SDL_free(fullnewpath);

    return result;
}

static Uint64 SDLCALL GENERIC_GetStorageSpaceRemaining(void *userdata)
{
    /* TODO: There's totally a way to query a folder root's quota... */
    return SDL_MAX_UINT64;
}

static const SDL_StorageInterface GENERIC_title_iface = {
    sizeof(SDL_StorageInterface),
    GENERIC_CloseStorage,
    NULL,   /* ready */
    GENERIC_EnumerateStorageDirectory,
    GENERIC_GetStoragePathInfo,
    GENERIC_ReadStorageFile,
    NULL,   /* write_file */
    NULL,   /* mkdir */
    NULL,   /* remove */
    NULL,   /* rename */
    NULL,   /* copy */
    NULL    /* space_remaining */
};

static SDL_Storage *GENERIC_Title_Create(const char *override, Uint32 props)
{
    SDL_Storage *result = NULL;
    char *basepath = NULL;

    if (override != NULL) {
        const size_t slen = SDL_strlen(override);
        if (slen > 0) {
            /* make sure override has a path separator at the end. If you're not on Windows and used '\\', that's on you. */
            const SDL_bool need_sep = ((override[slen - 1] != '/') && (override[slen - 1] != '\\')) ? SDL_TRUE : SDL_FALSE;
            if (SDL_asprintf(&basepath, "%s%s", override, need_sep ? "/" : "") == -1) {
                return NULL;
            }
        } else {
            /* override == "" -> empty base (not "/") */
            basepath = SDL_strdup("");
        }
    } else {
        /* SDL 2's SDL_GetBasePath() returns a copy */
        basepath = SDL_GetBasePath();
    }

    if (basepath != NULL) {
        result = SDL_OpenStorage(&GENERIC_title_iface, basepath);
        if (result == NULL) {
            SDL_free(basepath);  /* otherwise CloseStorage will free it. */
        }
    }

    return result;
}

TitleStorageBootStrap GENERIC_titlebootstrap = {
    "generic",
    "SDL generic title storage driver",
    GENERIC_Title_Create
};

static const SDL_StorageInterface GENERIC_user_iface = {
    sizeof(SDL_StorageInterface),
    GENERIC_CloseStorage,
    NULL,   /* ready */
    GENERIC_EnumerateStorageDirectory,
    GENERIC_GetStoragePathInfo,
    GENERIC_ReadStorageFile,
    GENERIC_WriteStorageFile,
    GENERIC_CreateStorageDirectory,
    GENERIC_RemoveStoragePath,
    GENERIC_RenameStoragePath,
    GENERIC_CopyStorageFile,
    GENERIC_GetStorageSpaceRemaining
};

static SDL_Storage *GENERIC_User_Create(const char *org, const char *app, Uint32 props)
{
    SDL_Storage *result;
    char *prefpath = SDL_GetPrefPath(org, app);
    if (prefpath == NULL) {
        return NULL;
    }

    result = SDL_OpenStorage(&GENERIC_user_iface, prefpath);
    if (result == NULL) {
        SDL_free(prefpath);  /* otherwise CloseStorage will free it. */
    }
    return result;
}

/* A slot's base path is followed by its name, in the same allocation */
static const char *GENERIC_GetSlot(void *userdata)
{
    const char *basepath = (const char *)userdata;
    return basepath + SDL_strlen(basepath) + 1;
}

static const SDL_StorageSlotInterface GENERIC_slot_iface = {
    GENERIC_GetSlot,
    NULL    /* set_save_info: there's nowhere to show it */
};

static SDL_Storage *GENERIC_User_CreateSlot(const char *org, const char *app, const char *slot, Uint32 flags)
{
    SDL_Storage *result;
    char *prefpath, *basepath;
    size_t pathlen, slotlen;

    if (flags) {
        /* There are no save and load screens to show */
        SDL_Unsupported();
        return NULL;
    }

    prefpath = SDL_GetPrefPath(org, app);
    if (prefpath == NULL) {
        return NULL;
    }
    pathlen = SDL_strlen(prefpath) + SDL_strlen(slot) + 1;
    slotlen = SDL_strlen(slot) + 1;
    basepath = (char *)SDL_malloc(pathlen + 1 + slotlen);
    if (!basepath) {
        SDL_free(prefpath);
        SDL_OutOfMemory();
        return NULL;
    }
    SDL_snprintf(basepath, pathlen + 1, "%s%s/", prefpath, slot);
    SDL_strlcpy(basepath + pathlen + 1, slot, slotlen);
    SDL_free(prefpath);

    /* Like SDL_GetPrefPath(), the folder is there to write to */
    if (!SDL_CreateDirectory(basepath)) {
        SDL_free(basepath);
        return NULL;
    }

    result = SDL_OpenStorageWithSlot(&GENERIC_user_iface, &GENERIC_slot_iface, basepath);
    if (result == NULL) {
        SDL_free(basepath);  /* otherwise CloseStorage will free it. */
    }
    return result;
}

UserStorageBootStrap GENERIC_userbootstrap = {
    "generic",
    "SDL generic user storage driver",
    GENERIC_User_Create,
    GENERIC_User_CreateSlot,
    SDL_FALSE,
    SDL_FALSE
};

static const SDL_StorageInterface GENERIC_file_iface = {
    sizeof(SDL_StorageInterface),
    GENERIC_CloseStorage,
    NULL,   /* ready */
    GENERIC_EnumerateStorageDirectory,
    GENERIC_GetStoragePathInfo,
    GENERIC_ReadStorageFile,
    GENERIC_WriteStorageFile,
    GENERIC_CreateStorageDirectory,
    GENERIC_RemoveStoragePath,
    GENERIC_RenameStoragePath,
    GENERIC_CopyStorageFile,
    GENERIC_GetStorageSpaceRemaining
};

SDL_Storage *GENERIC_OpenFileStorage(const char *path)
{
    SDL_Storage *result;
    char *basepath = NULL;
    char *prepend = NULL;
    size_t len;
    const char *appended_separator = "";
    int rc;

#ifdef __ANDROID__
    /* Use a base path of "." so the filesystem operations fall back to internal storage and the asset system */
    if (!path || !*path) {
        path = "./";
    }
#else
    SDL_bool is_absolute = SDL_FALSE;

    if (!path || !*path) {
#ifdef SDL_FSOPS_WINDOWS
        path = "C:/";
#else
        path = "/";
#endif
    }

#ifdef SDL_FSOPS_WINDOWS
    {
        const char ch = (char) SDL_toupper(path[0]);
        is_absolute = ((ch == '/') ||   /* some sort of absolute Unix-style path. */
                       (ch == '\\') ||  /* some sort of absolute Windows-style path. */
                       (((ch >= 'A') && (ch <= 'Z')) && (path[1] == ':') && ((path[2] == '\\') || (path[2] == '/')))) ? SDL_TRUE : SDL_FALSE;  /* an absolute path with a drive letter. */
    }
#else
    is_absolute = (path[0] == '/') ? SDL_TRUE : SDL_FALSE;   /* some sort of absolute Unix-style path. */
#endif
    if (!is_absolute) {
        prepend = SDL_GetCurrentDirectory();
        if (!prepend) {
            return NULL;
        }
    }
#endif /* __ANDROID__ */

    len = SDL_strlen(path);
#ifdef SDL_FSOPS_WINDOWS
    if ((path[len-1] != '/') && (path[len-1] != '\\')) {
        appended_separator = "/";
    }
#else
    if (path[len-1] != '/') {
        appended_separator = "/";
    }
#endif
    rc = SDL_asprintf(&basepath, "%s%s%s", prepend ? prepend : "", path, appended_separator);
    SDL_free(prepend);
    if (rc < 0) {
        return NULL;
    }

    result = SDL_OpenStorage(&GENERIC_file_iface, basepath);
    if (result == NULL) {
        SDL_free(basepath);
    }
    return result;
}

/* vi: set ts=4 sw=4 expandtab: */
