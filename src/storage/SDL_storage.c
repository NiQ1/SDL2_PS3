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

#include "../SDL_internal.h"

/* SDL 3's storage, from its src/storage/SDL_storage.c, with the additions
   at the end */

#include "SDL_hints.h"
#include "SDL_rwops.h"
#include "SDL_sysstorage.h"
#include "../filesystem/SDL_sysfilesystem.h"

/* Available title storage drivers */
static TitleStorageBootStrap *titlebootstrap[] = {
    &GENERIC_titlebootstrap,
    NULL
};

/* Available user storage drivers */
static UserStorageBootStrap *userbootstrap[] = {
#ifdef SDL_STORAGE_PRIVATE
    &PRIVATE_userbootstrap,
#endif
    &GENERIC_userbootstrap,
    NULL
};

struct SDL_Storage
{
    SDL_StorageInterface iface;
    void *userdata;
    SDL_StorageSlotInterface slot_iface;
};

#define CHECK_STORAGE_MAGIC()                      \
    if (!storage) {                                \
        SDL_SetError("Invalid storage container"); \
        return SDL_FALSE;                          \
    }

#define CHECK_STORAGE_MAGIC_RET(result)            \
    if (!storage) {                                \
        SDL_SetError("Invalid storage container"); \
        return result;                             \
    }

/* we don't make any effort to convert path separators here, because a)
   everything including Windows will accept a '/' separator and b) that
   conversion should probably happen in the storage backend anyhow. */

static SDL_bool ValidateStoragePath(const char *path)
{
    const char *ptr;
    const char *prev = path;

    if (SDL_strchr(path, '\\')) {
        SDL_SetError("Windows-style path separators ('\\') not permitted, use '/' instead.");
        return SDL_FALSE;
    }

    while ((ptr = SDL_strchr(prev, '/')) != NULL) {
        if ((SDL_strncmp(prev, "./", 2) == 0) || (SDL_strncmp(prev, "../", 3) == 0)) {
            SDL_SetError("Relative paths not permitted");
            return SDL_FALSE;
        }
        prev = ptr + 1;
    }

    /* check the last path element (or the only path element). */
    if ((SDL_strcmp(prev, ".") == 0) || (SDL_strcmp(prev, "..") == 0)) {
        SDL_SetError("Relative paths not permitted");
        return SDL_FALSE;
    }

    return SDL_TRUE;
}

SDL_Storage *SDL_OpenTitleStorage(const char *override, Uint32 props)
{
    SDL_Storage *storage = NULL;
    int i = 0;

    /* Select the proper storage driver */
    const char *driver_name = SDL_GetHint(SDL_HINT_STORAGE_TITLE_DRIVER);
    if (driver_name && *driver_name != 0) {
        const char *driver_attempt = driver_name;
        while (driver_attempt && *driver_attempt != 0 && !storage) {
            const char *driver_attempt_end = SDL_strchr(driver_attempt, ',');
            size_t driver_attempt_len = (driver_attempt_end) ? (driver_attempt_end - driver_attempt)
                                                                     : SDL_strlen(driver_attempt);

            for (i = 0; titlebootstrap[i]; ++i) {
                if ((driver_attempt_len == SDL_strlen(titlebootstrap[i]->name)) &&
                    (SDL_strncasecmp(titlebootstrap[i]->name, driver_attempt, driver_attempt_len) == 0)) {
                    storage = titlebootstrap[i]->create(override, props);
                    break;
                }
            }

            driver_attempt = (driver_attempt_end) ? (driver_attempt_end + 1) : NULL;
        }
    } else {
        for (i = 0; titlebootstrap[i]; ++i) {
            storage = titlebootstrap[i]->create(override, props);
            if (storage) {
                break;
            }
        }
    }
    if (!storage) {
        if (driver_name) {
            SDL_SetError("%s not available", driver_name);
        } else {
            SDL_SetError("No available title storage driver");
        }
    }
    return storage;
}

/* The user storage drivers, in the order to try them */
static UserStorageBootStrap *GetUserStorageDriver(const char **driver_attempt)
{
    const char *driver_name = SDL_GetHint(SDL_HINT_STORAGE_USER_DRIVER);
    int i;

    if (driver_name && *driver_name != 0) {
        while (*driver_attempt && **driver_attempt != 0) {
            const char *driver_attempt_end = SDL_strchr(*driver_attempt, ',');
            size_t driver_attempt_len = (driver_attempt_end) ? (driver_attempt_end - *driver_attempt)
                                                                     : SDL_strlen(*driver_attempt);
            const char *attempt = *driver_attempt;

            *driver_attempt = (driver_attempt_end) ? (driver_attempt_end + 1) : NULL;
            for (i = 0; userbootstrap[i]; ++i) {
                if ((driver_attempt_len == SDL_strlen(userbootstrap[i]->name)) &&
                    (SDL_strncasecmp(userbootstrap[i]->name, attempt, driver_attempt_len) == 0)) {
                    return userbootstrap[i];
                }
            }
        }
        return NULL;
    }
    return NULL;
}

SDL_Storage *SDL_OpenUserStorage(const char *org, const char *app, Uint32 props)
{
    SDL_Storage *storage = NULL;
    int i = 0;

    /* Select the proper storage driver */
    const char *driver_name = SDL_GetHint(SDL_HINT_STORAGE_USER_DRIVER);
    if (driver_name && *driver_name != 0) {
        const char *driver_attempt = driver_name;
        UserStorageBootStrap *driver;

        while (!storage && (driver = GetUserStorageDriver(&driver_attempt)) != NULL) {
            storage = driver->create(org, app, props);
        }
        if (!storage && !driver) {
            SDL_SetError("%s not available", driver_name);
        }
    } else {
        for (i = 0; userbootstrap[i]; ++i) {
            storage = userbootstrap[i]->create(org, app, props);
            if (storage || userbootstrap[i]->no_fallback) {
                break;
            }
        }
        if (!storage && !userbootstrap[i]) {
            SDL_SetError("No available user storage driver");
        }
    }
    return storage;
}

SDL_Storage *SDL_OpenFileStorage(const char *path)
{
    return GENERIC_OpenFileStorage(path);
}

SDL_Storage *SDL_OpenStorageWithSlot(const SDL_StorageInterface *iface, const SDL_StorageSlotInterface *slot_iface, void *userdata)
{
    SDL_Storage *storage;

    if (!iface) {
        SDL_InvalidParamError("iface");
        return NULL;
    }
    if (iface->version < sizeof(*iface)) {
        /* Update this to handle older versions of this interface */
        SDL_SetError("Invalid interface, should be initialized with SDL_INIT_INTERFACE()");
        return NULL;
    }

    storage = (SDL_Storage *)SDL_calloc(1, sizeof(*storage));
    if (storage) {
        SDL_memcpy(&storage->iface, iface, sizeof(*iface));
        storage->userdata = userdata;
        if (slot_iface) {
            SDL_memcpy(&storage->slot_iface, slot_iface, sizeof(*slot_iface));
        }
    } else {
        SDL_OutOfMemory();
    }
    return storage;
}

SDL_Storage *SDL_OpenStorage(const SDL_StorageInterface *iface, void *userdata)
{
    return SDL_OpenStorageWithSlot(iface, NULL, userdata);
}

SDL_bool SDL_CloseStorage(SDL_Storage *storage)
{
    SDL_bool result = SDL_TRUE;

    CHECK_STORAGE_MAGIC()

    if (storage->iface.close) {
        result = storage->iface.close(storage->userdata);
    }
    SDL_free(storage);
    return result;
}

SDL_bool SDL_StorageReady(SDL_Storage *storage)
{
    CHECK_STORAGE_MAGIC_RET(SDL_FALSE)

    if (storage->iface.ready) {
        return storage->iface.ready(storage->userdata);
    }
    return SDL_TRUE;
}

SDL_bool SDL_GetStorageFileSize(SDL_Storage *storage, const char *path, Uint64 *length)
{
    SDL_PathInfo info;

    if (SDL_GetStoragePathInfo(storage, path, &info)) {
        if (length) {
            *length = info.size;
        }
        return SDL_TRUE;
    } else {
        if (length) {
            *length = 0;
        }
        return SDL_FALSE;
    }
}

SDL_bool SDL_ReadStorageFile(SDL_Storage *storage, const char *path, void *destination, Uint64 length)
{
    CHECK_STORAGE_MAGIC()

    if (!path) {
        SDL_InvalidParamError("path");
        return SDL_FALSE;
    }
    if (!ValidateStoragePath(path)) {
        return SDL_FALSE;
    }
    if (length > 0 && !destination) {
        SDL_InvalidParamError("destination");
        return SDL_FALSE;
    }

    if (!storage->iface.read_file) {
        SDL_Unsupported();
        return SDL_FALSE;
    }

    return storage->iface.read_file(storage->userdata, path, destination, length);
}

SDL_bool SDL_WriteStorageFile(SDL_Storage *storage, const char *path, const void *source, Uint64 length)
{
    CHECK_STORAGE_MAGIC()

    if (!path) {
        SDL_InvalidParamError("path");
        return SDL_FALSE;
    }
    if (!ValidateStoragePath(path)) {
        return SDL_FALSE;
    }
    if (length > 0 && !source) {
        SDL_InvalidParamError("source");
        return SDL_FALSE;
    }

    if (!storage->iface.write_file) {
        SDL_Unsupported();
        return SDL_FALSE;
    }

    return storage->iface.write_file(storage->userdata, path, source, length);
}

SDL_bool SDL_CreateStorageDirectory(SDL_Storage *storage, const char *path)
{
    CHECK_STORAGE_MAGIC()

    if (!path) {
        SDL_InvalidParamError("path");
        return SDL_FALSE;
    }
    if (!ValidateStoragePath(path)) {
        return SDL_FALSE;
    }

    if (!storage->iface.mkdir) {
        SDL_Unsupported();
        return SDL_FALSE;
    }

    return storage->iface.mkdir(storage->userdata, path);
}

SDL_bool SDL_EnumerateStorageDirectory(SDL_Storage *storage, const char *path, SDL_EnumerateDirectoryCallback callback, void *userdata)
{
    CHECK_STORAGE_MAGIC()

    if (!path) {
        path = "";  /* we allow NULL to mean "root of the storage tree". */
    }

    if (!ValidateStoragePath(path)) {
        return SDL_FALSE;
    } else if (!storage->iface.enumerate) {
        SDL_Unsupported();
        return SDL_FALSE;
    }

    return storage->iface.enumerate(storage->userdata, path, callback, userdata);
}

SDL_bool SDL_RemoveStoragePath(SDL_Storage *storage, const char *path)
{
    CHECK_STORAGE_MAGIC()

    if (!path) {
        SDL_InvalidParamError("path");
        return SDL_FALSE;
    }
    if (!ValidateStoragePath(path)) {
        return SDL_FALSE;
    }

    if (!storage->iface.remove) {
        SDL_Unsupported();
        return SDL_FALSE;
    }

    return storage->iface.remove(storage->userdata, path);
}

SDL_bool SDL_RenameStoragePath(SDL_Storage *storage, const char *oldpath, const char *newpath)
{
    CHECK_STORAGE_MAGIC()

    if (!oldpath) {
        SDL_InvalidParamError("oldpath");
        return SDL_FALSE;
    }
    if (!newpath) {
        SDL_InvalidParamError("newpath");
        return SDL_FALSE;
    }

    if (!ValidateStoragePath(oldpath)) {
        return SDL_FALSE;
    }
    if (!ValidateStoragePath(newpath)) {
        return SDL_FALSE;
    }
    if (!storage->iface.rename) {
        SDL_Unsupported();
        return SDL_FALSE;
    }

    return storage->iface.rename(storage->userdata, oldpath, newpath);
}

SDL_bool SDL_CopyStorageFile(SDL_Storage *storage, const char *oldpath, const char *newpath)
{
    CHECK_STORAGE_MAGIC()

    if (!oldpath) {
        SDL_InvalidParamError("oldpath");
        return SDL_FALSE;
    }
    if (!newpath) {
        SDL_InvalidParamError("newpath");
        return SDL_FALSE;
    }

    if (!ValidateStoragePath(oldpath)) {
        return SDL_FALSE;
    }
    if (!ValidateStoragePath(newpath)) {
        return SDL_FALSE;
    }
    if (!storage->iface.copy) {
        SDL_Unsupported();
        return SDL_FALSE;
    }

    return storage->iface.copy(storage->userdata, oldpath, newpath);
}

SDL_bool SDL_GetStoragePathInfo(SDL_Storage *storage, const char *path, SDL_PathInfo *info)
{
    SDL_PathInfo dummy;

    if (!info) {
        info = &dummy;
    }
    SDL_zerop(info);

    CHECK_STORAGE_MAGIC()

    if (!path) {
        SDL_InvalidParamError("path");
        return SDL_FALSE;
    }
    if (!ValidateStoragePath(path)) {
        return SDL_FALSE;
    }

    if (!storage->iface.info) {
        SDL_Unsupported();
        return SDL_FALSE;
    }

    return storage->iface.info(storage->userdata, path, info);
}

Uint64 SDL_GetStorageSpaceRemaining(SDL_Storage *storage)
{
    CHECK_STORAGE_MAGIC_RET(0)

    if (!storage->iface.space_remaining) {
        SDL_Unsupported();
        return 0;
    }

    return storage->iface.space_remaining(storage->userdata);
}

static SDL_bool GlobStorageDirectoryGetPathInfo(const char *path, SDL_PathInfo *info, void *userdata)
{
    return SDL_GetStoragePathInfo((SDL_Storage *) userdata, path, info);
}

static SDL_bool GlobStorageDirectoryEnumerator(const char *path, SDL_EnumerateDirectoryCallback cb, void *cbuserdata, void *userdata)
{
    return SDL_EnumerateStorageDirectory((SDL_Storage *) userdata, path, cb, cbuserdata);
}

char **SDL_GlobStorageDirectory(SDL_Storage *storage, const char *path, const char *pattern, SDL_GlobFlags flags, int *count)
{
    CHECK_STORAGE_MAGIC_RET(NULL)

    if (!path) {
        path = "";  /* we allow NULL to mean "root of the storage tree". */
    }

    if (!ValidateStoragePath(path)) {
        return NULL;
    }

    return SDL_InternalGlobDirectory(path, pattern, flags, count, GlobStorageDirectoryEnumerator, GlobStorageDirectoryGetPathInfo, storage);
}


/* Additions, which SDL 3 doesn't have */

#define SDL_STORAGE_SLOT_UI_FLAGS (SDL_STORAGE_SLOT_CONFIRM_LOAD | SDL_STORAGE_SLOT_CONFIRM_SAVE | \
                                   SDL_STORAGE_SLOT_DIALOG_LOAD | SDL_STORAGE_SLOT_DIALOG_SAVE)

static SDL_bool ValidateSlotName(const char *slot)
{
    size_t i, len = SDL_strlen(slot);

    if (len == 0 || len > SDL_STORAGE_SLOT_NAME_MAX) {
        SDL_SetError("Slot names are 1 to %d characters", SDL_STORAGE_SLOT_NAME_MAX);
        return SDL_FALSE;
    }
    for (i = 0; i < len; ++i) {
        const char c = slot[i];
        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c == '-')) {
            SDL_SetError("Slot names are letters, digits, underscores and hyphens");
            return SDL_FALSE;
        }
    }
    return SDL_TRUE;
}

SDL_Storage *SDL_OpenUserStorageSlot(const char *org, const char *app, const char *slot, Uint32 flags)
{
    SDL_Storage *storage = NULL;
    const char *driver_name = SDL_GetHint(SDL_HINT_STORAGE_USER_DRIVER);
    int i;

    if (flags & ~SDL_STORAGE_SLOT_UI_FLAGS) {
        SDL_InvalidParamError("flags");
        return NULL;
    }
    if (slot) {
        if (!ValidateSlotName(slot)) {
            return NULL;
        }
    } else if (!(flags & (SDL_STORAGE_SLOT_DIALOG_LOAD | SDL_STORAGE_SLOT_DIALOG_SAVE))) {
        SDL_InvalidParamError("slot");
        return NULL;
    }

    if (driver_name && *driver_name != 0) {
        const char *driver_attempt = driver_name;
        UserStorageBootStrap *driver;

        while (!storage && (driver = GetUserStorageDriver(&driver_attempt)) != NULL) {
            if (driver->create_slot) {
                storage = driver->create_slot(org, app, slot, flags);
            }
        }
        if (!storage && !driver) {
            SDL_SetError("%s not available", driver_name);
        }
    } else {
        for (i = 0; userbootstrap[i]; ++i) {
            if (userbootstrap[i]->create_slot) {
                storage = userbootstrap[i]->create_slot(org, app, slot, flags);
                if (storage || userbootstrap[i]->no_fallback) {
                    break;
                }
            }
        }
    }
    return storage;
}

SDL_bool SDL_HasStorageSlotDialogs(void)
{
    const char *driver_name = SDL_GetHint(SDL_HINT_STORAGE_USER_DRIVER);
    int i;

    /* The first driver that would open a slot */
    if (driver_name && *driver_name != 0) {
        const char *driver_attempt = driver_name;
        UserStorageBootStrap *driver;

        while ((driver = GetUserStorageDriver(&driver_attempt)) != NULL) {
            if (driver->create_slot) {
                return driver->has_slot_dialogs;
            }
        }
        return SDL_FALSE;
    }
    for (i = 0; userbootstrap[i]; ++i) {
        if (userbootstrap[i]->create_slot) {
            return userbootstrap[i]->has_slot_dialogs;
        }
    }
    return SDL_FALSE;
}

const char *SDL_GetStorageSlot(SDL_Storage *storage)
{
    CHECK_STORAGE_MAGIC_RET(NULL)

    if (!storage->slot_iface.get_slot) {
        return NULL;
    }
    return storage->slot_iface.get_slot(storage->userdata);
}

SDL_bool SDL_SetStorageSaveInfo(SDL_Storage *storage, const char *title, const char *subtitle, const char *detail)
{
    CHECK_STORAGE_MAGIC()

    if (!storage->slot_iface.set_save_info) {
        return SDL_TRUE; /* not shown here */
    }
    return storage->slot_iface.set_save_info(storage->userdata, title, subtitle, detail);
}

/* Copying between a folder and storage, a file at a time, entering folders
   as they're found */
typedef struct CopyFolderData
{
    SDL_Storage *storage;
    const char *folder;  /* with a separator at the end */
    const char *path;    /* in the storage, empty, or with a '/' at the end */
    size_t base_len;     /* of the folder, or the path, being enumerated */
    SDL_bool to_storage;
    SDL_bool failed;
} CopyFolderData;

static SDL_bool CopyFileToStorage(CopyFolderData *data, const char *from, const char *to, Uint64 size)
{
    SDL_RWops *rw;
    void *buffer;
    SDL_bool result = SDL_FALSE;

    if (size > SDL_SIZE_MAX) {
        SDL_SetError("'%s' is too big", from);
        return SDL_FALSE;
    }
    buffer = SDL_malloc(size ? (size_t)size : 1);
    if (!buffer) {
        SDL_OutOfMemory();
        return SDL_FALSE;
    }
    rw = SDL_RWFromFile(from, "rb");
    if (rw) {
        if (size == 0 || SDL_RWread(rw, buffer, (size_t)size, 1) == 1) {
            result = SDL_WriteStorageFile(data->storage, to, buffer, size);
        } else {
            SDL_SetError("Couldn't read '%s'", from);
        }
        SDL_RWclose(rw);
    }
    SDL_free(buffer);
    return result;
}

static SDL_bool CopyFileFromStorage(CopyFolderData *data, const char *from, const char *to, Uint64 size)
{
    SDL_RWops *rw;
    void *buffer;
    SDL_bool result = SDL_FALSE;

    if (size > SDL_SIZE_MAX) {
        SDL_SetError("'%s' is too big", from);
        return SDL_FALSE;
    }
    buffer = SDL_malloc(size ? (size_t)size : 1);
    if (!buffer) {
        SDL_OutOfMemory();
        return SDL_FALSE;
    }
    if (SDL_ReadStorageFile(data->storage, from, buffer, size)) {
        rw = SDL_RWFromFile(to, "wb");
        if (rw) {
            if (size == 0 || SDL_RWwrite(rw, buffer, (size_t)size, 1) == 1) {
                result = SDL_TRUE;
            } else {
                SDL_SetError("Couldn't write '%s'", to);
            }
            if (SDL_RWclose(rw) < 0) {
                result = SDL_FALSE;
            }
        }
    }
    SDL_free(buffer);
    return result;
}

static SDL_EnumerationResult SDLCALL CopyFolderCallback(void *userdata, const char *dirname, const char *fname)
{
    CopyFolderData *data = (CopyFolderData *)userdata;
    /* The entry's path relative to what's being copied */
    const char *relative_dir = dirname + data->base_len;
    char *from = NULL, *to = NULL;
    SDL_PathInfo info;
    SDL_bool ok = SDL_FALSE;

    if (data->to_storage) {
        char *ptr;

        if (SDL_asprintf(&from, "%s%s", dirname, fname) < 0 ||
            SDL_asprintf(&to, "%s%s%s", data->path, relative_dir, fname) < 0) {
            goto done;
        }
        /* Windows gives '\\' separators, and storage only takes '/' */
        for (ptr = to; *ptr; ++ptr) {
            if (*ptr == '\\') {
                *ptr = '/';
            }
        }
        if (!SDL_GetPathInfo(from, &info)) {
            goto done;
        }
        if (info.type == SDL_PATHTYPE_DIRECTORY) {
            ok = SDL_CreateStorageDirectory(data->storage, to) &&
                 SDL_EnumerateDirectory(from, CopyFolderCallback, data);
        } else if (info.type == SDL_PATHTYPE_FILE) {
            ok = CopyFileToStorage(data, from, to, info.size);
        } else {
            ok = SDL_TRUE; /* not something that can be copied */
        }
    } else {
        if (SDL_asprintf(&from, "%s%s", dirname, fname) < 0 ||
            SDL_asprintf(&to, "%s%s%s", data->folder, relative_dir, fname) < 0) {
            goto done;
        }
        if (!SDL_GetStoragePathInfo(data->storage, from, &info)) {
            goto done;
        }
        if (info.type == SDL_PATHTYPE_DIRECTORY) {
            ok = SDL_CreateDirectory(to) &&
                 SDL_EnumerateStorageDirectory(data->storage, from, CopyFolderCallback, data);
        } else {
            ok = CopyFileFromStorage(data, from, to, info.size);
        }
    }

done:
    SDL_free(from);
    SDL_free(to);
    if (!ok) {
        data->failed = SDL_TRUE;
        return SDL_ENUM_FAILURE;
    }
    return SDL_ENUM_CONTINUE;
}

/* The folder with a separator at the end, and the storage path with a '/'
   at the end unless it's the root */
static SDL_bool PrepareCopyFolder(CopyFolderData *data, const char *folder, const char *path, char **folder_copy, char **path_copy)
{
    size_t len;

    *folder_copy = NULL;
    *path_copy = NULL;
    if (!folder || !*folder) {
        SDL_InvalidParamError("folder");
        return SDL_FALSE;
    }
    if (!path) {
        path = "";
    }
    len = SDL_strlen(folder);
    if (SDL_asprintf(folder_copy, "%s%s", folder, (folder[len - 1] == '/' || folder[len - 1] == '\\') ? "" : "/") < 0) {
        return SDL_FALSE;
    }
    len = SDL_strlen(path);
    if (SDL_asprintf(path_copy, "%s%s", path, (len == 0 || path[len - 1] == '/') ? "" : "/") < 0) {
        SDL_free(*folder_copy);
        *folder_copy = NULL;
        return SDL_FALSE;
    }
    data->folder = *folder_copy;
    data->path = *path_copy;
    return SDL_TRUE;
}

SDL_bool SDL_CopyFolderToStorage(SDL_Storage *storage, const char *folder, const char *path)
{
    CopyFolderData data;
    char *folder_copy, *path_copy;
    SDL_bool result;

    CHECK_STORAGE_MAGIC()

    SDL_zero(data);
    data.storage = storage;
    data.to_storage = SDL_TRUE;
    if (!PrepareCopyFolder(&data, folder, path, &folder_copy, &path_copy)) {
        return SDL_FALSE;
    }
    if (*path_copy && !SDL_CreateStorageDirectory(storage, path_copy)) {
        result = SDL_FALSE;
    } else {
        /* The directory names given to the callback start with the folder */
        data.base_len = SDL_strlen(folder_copy);
        result = SDL_EnumerateDirectory(folder_copy, CopyFolderCallback, &data) && !data.failed;
    }
    SDL_free(folder_copy);
    SDL_free(path_copy);
    return result;
}

SDL_bool SDL_CopyStorageToFolder(SDL_Storage *storage, const char *path, const char *folder)
{
    CopyFolderData data;
    char *folder_copy, *path_copy;
    SDL_bool result;

    CHECK_STORAGE_MAGIC()

    SDL_zero(data);
    data.storage = storage;
    data.to_storage = SDL_FALSE;
    if (!PrepareCopyFolder(&data, folder, path, &folder_copy, &path_copy)) {
        return SDL_FALSE;
    }
    if (!SDL_CreateDirectory(folder_copy)) {
        result = SDL_FALSE;
    } else {
        /* The directory names given to the callback start with the path */
        data.base_len = SDL_strlen(path_copy);
        result = SDL_EnumerateStorageDirectory(storage, path_copy, CopyFolderCallback, &data) && !data.failed;
    }
    SDL_free(folder_copy);
    SDL_free(path_copy);
    return result;
}

/* vi: set ts=4 sw=4 expandtab: */
