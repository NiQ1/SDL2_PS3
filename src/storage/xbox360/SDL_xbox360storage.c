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

#if defined(SDL_STORAGE_PRIVATE) && defined(__XBOX360__)

/* User storage in the Xbox 360's saved games.

   A slot is a saved game (XContent of type XCONTENTTYPE_SAVEDGAME) of the
   signed-in profile, whose file name is the slot's name in capitals. While
   the storage is open, the saved game is mounted as a drive ("sdlsave0:\"
   and so on) and the storage's files are its files; the system keeps
   changes when it's closed (XContentClose()).

   - The profile is the first one signed in. If none is, the system's
     sign-in screen is shown.
   - A slot that doesn't exist yet opens empty, and the saved game is only
     created when something is written to it. That's when the system's
     storage device selector is shown, if there's more than one device to
     save to; the device picked is used for the rest of the session. If
     the player doesn't pick one, writing fails, and the player isn't asked
     again until the storage is opened again.
   - The saved game's name in the dashboard is the subtitle given to
     SDL_SetStorageSaveInfo() (or else its title, or else the application's
     name, with the slot's name after it if it isn't the default slot),
     when it's created. Its thumbnail is the SDL_HINT_STORAGE_ICON PNG.
   - A damaged saved game opens empty, and is replaced when something is
     written to it.
   - There are no save and load screens: the slot flags aren't supported.
   - The program needs a title ID (in its Image Conversion settings), or
     the system refuses to store content.
*/

#include "SDL_hints.h"
#include "SDL_rwops.h"
#include "SDL_atomic.h"
#include "../SDL_sysstorage.h"
#include "../../filesystem/SDL_sysfilesystem.h"
#include "../../core/windows/SDL_windows.h"
#include "../../core/xbox360/SDL_xbox360.h"

#define X360_DEFAULT_SLOT "DATA"

typedef struct X360_Storage
{
    DWORD user;
    XCONTENT_DATA content;   /* its DeviceID is 0 until it exists */
    char root[16];           /* the drive's name, "sdlsave0" */
    char base[20];           /* "sdlsave0:\" */
    SDL_bool mounted;        /* whether the saved game exists and is mounted */
    SDL_bool damaged;        /* whether it's damaged, to be replaced */
    SDL_bool declined;       /* whether the player didn't pick a device */
    char slot[SDL_STORAGE_SLOT_NAME_MAX + 1];
} X360_Storage;

static SDL_atomic_t X360_next_root;

/* The device each profile's saved games go to, once picked */
static XCONTENTDEVICEID X360_device[XUSER_MAX_COUNT];

static SDL_bool X360_SetErrorCode(const char *what, DWORD rc)
{
    if (rc == ERROR_FUNCTION_FAILED) {
        /* What the system says when the program has no title ID */
        SDL_SetError("%s failed (error %lu); does the program have a title ID?", what, (unsigned long)rc);
    } else {
        SDL_SetError("%s failed (error %lu)", what, (unsigned long)rc);
    }
    return SDL_FALSE;
}

/* Waits for an asynchronous call that shows system UI, showing frames for
   it, and returns its result */
static DWORD X360_Wait(XOVERLAPPED *overlapped, DWORD rc)
{
    if (rc != ERROR_IO_PENDING) {
        return rc;
    }
    while (!XHasOverlappedIoCompleted(overlapped)) {
        XBOX360_SystemUIFrame();
    }
    return XGetOverlappedResult(overlapped, NULL, TRUE);
}

/* Shows the system's sign-in screen and waits until it's closed */
static void X360_ShowSignIn(void)
{
    HANDLE listener = XNotifyCreateListener(XNOTIFY_SYSTEM);
    SDL_bool shown = SDL_FALSE;
    DWORD id;
    ULONG_PTR param;

    if (!listener) {
        return;
    }
    if (XShowSigninUI(1, XSSUI_FLAGS_LOCALSIGNINONLY) == ERROR_SUCCESS) {
        for (;;) {
            if (XNotifyGetNext(listener, 0, &id, &param)) {
                if (id == XN_SYS_UI) {
                    if (param) {
                        shown = SDL_TRUE;
                    } else if (shown) {
                        break;
                    }
                }
            } else {
                XBOX360_SystemUIFrame();
            }
        }
    }
    CloseHandle(listener);
}

/* The first signed-in profile, or XUSER_INDEX_NONE */
static DWORD X360_FindUser(void)
{
    DWORD i;
    for (i = 0; i < XUSER_MAX_COUNT; ++i) {
        if (XUserGetSigninState(i) != eXUserSigninState_NotSignedIn) {
            return i;
        }
    }
    return XUSER_INDEX_NONE;
}

static DWORD X360_GetUser(void)
{
    DWORD user = X360_FindUser();
    if (user == XUSER_INDEX_NONE) {
        X360_ShowSignIn();
        user = X360_FindUser();
        if (user == XUSER_INDEX_NONE) {
            SDL_SetError("No profile is signed in");
        }
    }
    return user;
}

/* Looks for the slot's saved game on any device, preferring the one the
   profile's saves go to */
static SDL_bool X360_FindContent(X360_Storage *storage)
{
    XCONTENT_DATA items[16];
    HANDLE handle;
    DWORD count, i;
    SDL_bool found = SDL_FALSE;

    if (XContentCreateEnumerator(storage->user, XCONTENTDEVICE_ANY, XCONTENTTYPE_SAVEDGAME, 0,
                                 SDL_arraysize(items), NULL, &handle) != ERROR_SUCCESS) {
        return SDL_FALSE;
    }
    while (XEnumerate(handle, items, sizeof(items), &count, NULL) == ERROR_SUCCESS && count > 0) {
        for (i = 0; i < count; ++i) {
            if (SDL_strcasecmp(items[i].szFileName, storage->content.szFileName) == 0 &&
                (!found || items[i].DeviceID == X360_device[storage->user])) {
                storage->content = items[i];
                found = SDL_TRUE;
            }
        }
    }
    CloseHandle(handle);
    return found;
}

static SDL_bool X360_Mount(X360_Storage *storage, DWORD flags)
{
    DWORD disposition = 0;
    DWORD rc = XContentCreate(storage->user, storage->root, &storage->content, flags, &disposition, NULL, NULL);

    if (rc == ERROR_FILE_CORRUPT) {
        storage->damaged = SDL_TRUE;
        return SDL_TRUE;  /* opens empty */
    }
    if (rc != ERROR_SUCCESS) {
        return X360_SetErrorCode("XContentCreate", rc);
    }
    storage->mounted = SDL_TRUE;
    return SDL_TRUE;
}

/* The thumbnail the dashboard shows, from SDL_HINT_STORAGE_ICON */
static void X360_SetThumbnail(X360_Storage *storage)
{
    const char *icon = SDL_GetHint(SDL_HINT_STORAGE_ICON);
    SDL_RWops *rw;
    Sint64 size;
    void *data;

    if (!icon || !*icon) {
        return;
    }
    rw = SDL_RWFromFile(icon, "rb");
    if (!rw) {
        return;
    }
    size = SDL_RWsize(rw);
    data = (size > 0) ? SDL_malloc((size_t)size) : NULL;
    if (data && SDL_RWread(rw, data, (size_t)size, 1) == 1) {
        XContentSetThumbnail(storage->user, &storage->content, (const BYTE *)data, (DWORD)size, NULL);
    }
    SDL_free(data);
    SDL_RWclose(rw);
}

/* Creates the saved game, for something to be written to it */
static SDL_bool X360_Create(X360_Storage *storage, Uint64 bytes)
{
    XCONTENTDEVICEID device;

    if (storage->mounted) {
        return SDL_TRUE;
    }
    if (storage->declined) {
        SDL_SetError("No storage device was picked to save to");
        return SDL_FALSE;
    }

    if (storage->damaged) {
        /* Replaced on the device it's on */
        DWORD rc = XContentDelete(storage->user, &storage->content, NULL);
        if (rc != ERROR_SUCCESS) {
            return X360_SetErrorCode("XContentDelete", rc);
        }
        storage->damaged = SDL_FALSE;
    } else {
        device = X360_device[storage->user];
        if (!device || XContentGetDeviceState(device, NULL) != ERROR_SUCCESS) {
            /* The player picks a device, if there's more than one */
            XOVERLAPPED overlapped;
            ULARGE_INTEGER requested;
            DWORD rc;

            SDL_zero(overlapped);
            requested.QuadPart = XContentCalculateSize(bytes, 1);
            device = 0;
            rc = X360_Wait(&overlapped, XShowDeviceSelectorUI(storage->user, XCONTENTTYPE_SAVEDGAME, 0, requested, &device, &overlapped));
            if (rc != ERROR_SUCCESS || !device) {
                storage->declined = SDL_TRUE;
                SDL_SetError("No storage device was picked to save to");
                return SDL_FALSE;
            }
            X360_device[storage->user] = device;
        }
        storage->content.DeviceID = device;
    }

    if (!X360_Mount(storage, XCONTENTFLAG_CREATEALWAYS)) {
        return SDL_FALSE;
    }
    if (!storage->mounted) {
        SDL_SetError("The saved game is damaged");
        return SDL_FALSE;
    }
    X360_SetThumbnail(storage);
    return SDL_TRUE;
}

static char *X360_FullPath(X360_Storage *storage, const char *path)
{
    char *result = NULL;
    if (SDL_asprintf(&result, "%s%s", storage->base, path) < 0) {
        SDL_OutOfMemory();
        return NULL;
    }
    return result;
}

static SDL_bool X360_IsRoot(const char *path)
{
    return (!*path || SDL_strcmp(path, "/") == 0) ? SDL_TRUE : SDL_FALSE;
}

static SDL_bool X360_NotFound(void)
{
    SDL_SetError("Path not found");
    return SDL_FALSE;
}

static SDL_bool SDLCALL X360_CloseStorage(void *userdata)
{
    X360_Storage *storage = (X360_Storage *)userdata;
    SDL_bool result = SDL_TRUE;

    if (storage->mounted) {
        DWORD rc = XContentClose(storage->root, NULL);
        if (rc != ERROR_SUCCESS) {
            result = X360_SetErrorCode("XContentClose", rc);
        }
    }
    SDL_free(storage);
    return result;
}

typedef struct X360_EnumerateData
{
    size_t base_len;
    SDL_EnumerateDirectoryCallback callback;
    void *userdata;
} X360_EnumerateData;

/* The directory's name without the drive */
static SDL_EnumerationResult SDLCALL X360_EnumerateCallback(void *userdata, const char *dirname, const char *fname)
{
    const X360_EnumerateData *data = (const X360_EnumerateData *)userdata;
    return data->callback(data->userdata, dirname + data->base_len, fname);
}

static SDL_bool SDLCALL X360_EnumerateStorageDirectory(void *userdata, const char *path, SDL_EnumerateDirectoryCallback callback, void *callback_userdata)
{
    X360_Storage *storage = (X360_Storage *)userdata;
    X360_EnumerateData data;
    char *fullpath;
    SDL_bool result;

    if (!storage->mounted) {
        return X360_IsRoot(path) ? SDL_TRUE : X360_NotFound();
    }
    fullpath = X360_FullPath(storage, path);
    if (!fullpath) {
        return SDL_FALSE;
    }
    data.base_len = SDL_strlen(storage->base);
    data.callback = callback;
    data.userdata = callback_userdata;
    result = SDL_EnumerateDirectory(fullpath, X360_EnumerateCallback, &data);
    SDL_free(fullpath);
    return result;
}

static SDL_bool SDLCALL X360_GetStoragePathInfo(void *userdata, const char *path, SDL_PathInfo *info)
{
    X360_Storage *storage = (X360_Storage *)userdata;
    char *fullpath;
    SDL_bool result;

    if (!storage->mounted) {
        if (!X360_IsRoot(path)) {
            return X360_NotFound();
        }
        SDL_zerop(info);
        info->type = SDL_PATHTYPE_DIRECTORY;
        return SDL_TRUE;
    }
    fullpath = X360_FullPath(storage, path);
    if (!fullpath) {
        return SDL_FALSE;
    }
    result = SDL_GetPathInfo(fullpath, info);
    SDL_free(fullpath);
    return result;
}

static SDL_bool SDLCALL X360_ReadStorageFile(void *userdata, const char *path, void *destination, Uint64 length)
{
    X360_Storage *storage = (X360_Storage *)userdata;
    SDL_bool result = SDL_FALSE;
    char *fullpath;
    SDL_RWops *rw;

    if (!storage->mounted) {
        return X360_NotFound();
    }
    if (length > SDL_SIZE_MAX) {
        SDL_SetError("Read size exceeds SDL_SIZE_MAX");
        return SDL_FALSE;
    }
    fullpath = X360_FullPath(storage, path);
    if (!fullpath) {
        return SDL_FALSE;
    }
    rw = SDL_RWFromFile(fullpath, "rb");
    if (rw) {
        if (length == 0 || SDL_RWread(rw, destination, 1, (size_t)length) == (size_t)length) {
            result = SDL_TRUE;
        } else {
            SDL_SetError("File length did not exactly match the destination length");
        }
        SDL_RWclose(rw);
    }
    SDL_free(fullpath);
    return result;
}

static SDL_bool SDLCALL X360_WriteStorageFile(void *userdata, const char *path, const void *source, Uint64 length)
{
    X360_Storage *storage = (X360_Storage *)userdata;
    SDL_bool result = SDL_FALSE;
    char *fullpath;
    SDL_RWops *rw;

    if (length > SDL_SIZE_MAX) {
        SDL_SetError("Write size exceeds SDL_SIZE_MAX");
        return SDL_FALSE;
    }
    if (!X360_Create(storage, length)) {
        return SDL_FALSE;
    }
    fullpath = X360_FullPath(storage, path);
    if (!fullpath) {
        return SDL_FALSE;
    }
    rw = SDL_RWFromFile(fullpath, "wb");
    if (rw) {
        result = (length == 0 || SDL_RWwrite(rw, source, 1, (size_t)length) == (size_t)length) ? SDL_TRUE : SDL_FALSE;
        if (SDL_RWclose(rw) < 0) {
            result = SDL_FALSE;
        }
    }
    SDL_free(fullpath);
    return result;
}

static SDL_bool SDLCALL X360_CreateStorageDirectory(void *userdata, const char *path)
{
    X360_Storage *storage = (X360_Storage *)userdata;
    char *fullpath;
    SDL_bool result;

    if (!X360_Create(storage, 0)) {
        return SDL_FALSE;
    }
    fullpath = X360_FullPath(storage, path);
    if (!fullpath) {
        return SDL_FALSE;
    }
    result = SDL_CreateDirectory(fullpath);
    SDL_free(fullpath);
    return result;
}

static SDL_bool SDLCALL X360_RemoveStoragePath(void *userdata, const char *path)
{
    X360_Storage *storage = (X360_Storage *)userdata;
    char *fullpath;
    SDL_bool result;

    if (!storage->mounted) {
        return SDL_TRUE;  /* nothing there to remove */
    }
    fullpath = X360_FullPath(storage, path);
    if (!fullpath) {
        return SDL_FALSE;
    }
    result = SDL_RemovePath(fullpath);
    SDL_free(fullpath);
    return result;
}

static SDL_bool SDLCALL X360_RenameStoragePath(void *userdata, const char *oldpath, const char *newpath)
{
    X360_Storage *storage = (X360_Storage *)userdata;
    char *fulloldpath, *fullnewpath;
    SDL_bool result = SDL_FALSE;

    if (!storage->mounted) {
        return X360_NotFound();
    }
    fulloldpath = X360_FullPath(storage, oldpath);
    fullnewpath = X360_FullPath(storage, newpath);
    if (fulloldpath && fullnewpath) {
        result = SDL_RenamePath(fulloldpath, fullnewpath);
    }
    SDL_free(fulloldpath);
    SDL_free(fullnewpath);
    return result;
}

static SDL_bool SDLCALL X360_CopyStorageFile(void *userdata, const char *oldpath, const char *newpath)
{
    X360_Storage *storage = (X360_Storage *)userdata;
    char *fulloldpath, *fullnewpath;
    SDL_bool result = SDL_FALSE;

    if (!storage->mounted) {
        return X360_NotFound();
    }
    fulloldpath = X360_FullPath(storage, oldpath);
    fullnewpath = X360_FullPath(storage, newpath);
    if (fulloldpath && fullnewpath) {
        result = SDL_CopyFile(fulloldpath, fullnewpath);
    }
    SDL_free(fulloldpath);
    SDL_free(fullnewpath);
    return result;
}

/* The free space on the device the saved game is on, or will go to */
static Uint64 SDLCALL X360_GetStorageSpaceRemaining(void *userdata)
{
    X360_Storage *storage = (X360_Storage *)userdata;
    XCONTENTDEVICEID device = storage->content.DeviceID ? storage->content.DeviceID : X360_device[storage->user];
    XDEVICE_DATA data;

    if (!device || XContentGetDeviceData(device, &data) != ERROR_SUCCESS) {
        return SDL_MAX_UINT64;  /* not known until a device is picked */
    }
    return data.ulDeviceFreeBytes;
}

static const SDL_StorageInterface X360_user_iface = {
    sizeof(SDL_StorageInterface),
    X360_CloseStorage,
    NULL, /* ready */
    X360_EnumerateStorageDirectory,
    X360_GetStoragePathInfo,
    X360_ReadStorageFile,
    X360_WriteStorageFile,
    X360_CreateStorageDirectory,
    X360_RemoveStoragePath,
    X360_RenameStoragePath,
    X360_CopyStorageFile,
    X360_GetStorageSpaceRemaining
};

static const char *X360_GetSlot(void *userdata)
{
    X360_Storage *storage = (X360_Storage *)userdata;
    return storage->slot;
}

static void X360_SetDisplayName(X360_Storage *storage, const char *name)
{
    if (MultiByteToWideChar(CP_UTF8, 0, name, -1, storage->content.szDisplayName, XCONTENT_MAX_DISPLAYNAME_LENGTH) == 0) {
        /* Too long: as much as fits */
        storage->content.szDisplayName[XCONTENT_MAX_DISPLAYNAME_LENGTH - 1] = 0;
    }
}

/* The dashboard shows the saved game's name, given when it's created */
static SDL_bool X360_SetSaveInfo(void *userdata, const char *title, const char *subtitle, const char *detail)
{
    X360_Storage *storage = (X360_Storage *)userdata;

    (void)detail;
    if (subtitle && *subtitle) {
        X360_SetDisplayName(storage, subtitle);
    } else if (title && *title) {
        X360_SetDisplayName(storage, title);
    }
    return SDL_TRUE;
}

static const SDL_StorageSlotInterface X360_slot_iface = {
    X360_GetSlot,
    X360_SetSaveInfo
};

static SDL_Storage *X360_User_CreateSlot(const char *org, const char *app, const char *slot, Uint32 flags)
{
    X360_Storage *storage;
    SDL_Storage *result;
    char *name = NULL;
    size_t i;

    (void)org;
    if (flags) {
        SDL_SetError("The Xbox 360 has no save and load screens");
        return NULL;
    }
    if (!slot) {
        SDL_InvalidParamError("slot");
        return NULL;
    }

    storage = (X360_Storage *)SDL_calloc(1, sizeof(*storage));
    if (!storage) {
        SDL_OutOfMemory();
        return NULL;
    }
    storage->user = X360_GetUser();
    if (storage->user == XUSER_INDEX_NONE) {
        SDL_free(storage);
        return NULL;
    }
    SDL_snprintf(storage->root, sizeof(storage->root), "sdlsave%d", SDL_AtomicAdd(&X360_next_root, 1) % 1000);
    SDL_snprintf(storage->base, sizeof(storage->base), "%s:\\", storage->root);
    SDL_strlcpy(storage->slot, slot, sizeof(storage->slot));

    /* The saved game is the slot's name, in capitals */
    storage->content.dwContentType = XCONTENTTYPE_SAVEDGAME;
    for (i = 0; slot[i] && i < XCONTENT_MAX_FILENAME_LENGTH - 1; ++i) {
        storage->content.szFileName[i] = (char)SDL_toupper((unsigned char)slot[i]);
    }
    if (!app || !*app) {
        app = "Saved game";
    }
    if (SDL_strcasecmp(slot, X360_DEFAULT_SLOT) == 0) {
        X360_SetDisplayName(storage, app);
    } else if (SDL_asprintf(&name, "%s - %s", app, slot) >= 0) {
        X360_SetDisplayName(storage, name);
        SDL_free(name);
    }

    if (X360_FindContent(storage) && !X360_Mount(storage, XCONTENTFLAG_OPENEXISTING)) {
        SDL_free(storage);
        return NULL;
    }

    result = SDL_OpenStorageWithSlot(&X360_user_iface, &X360_slot_iface, storage);
    if (!result) {
        if (storage->mounted) {
            XContentClose(storage->root, NULL);
        }
        SDL_free(storage);
    }
    return result;
}

static SDL_Storage *X360_User_Create(const char *org, const char *app, Uint32 props)
{
    (void)props;
    return X360_User_CreateSlot(org, app, X360_DEFAULT_SLOT, 0);
}

UserStorageBootStrap PRIVATE_userbootstrap = {
    "xbox360",
    "Xbox 360 saved games",
    X360_User_Create,
    X360_User_CreateSlot,
    SDL_FALSE, /* has_slot_dialogs */
    SDL_TRUE   /* no_fallback: there are no files to fall back to */
};

#endif /* SDL_STORAGE_PRIVATE && __XBOX360__ */

/* vi: set ts=4 sw=4 expandtab: */
