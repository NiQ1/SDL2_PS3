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

/**
 * # CategoryStorage
 *
 * The storage API from SDL 3, for SDL 2.
 *
 * Storage is a high-level API for the files a game reads and the data it
 * saves, which works the same on platforms where that's ordinary files and
 * on consoles where it isn't:
 *
 * - Title storage is the game's own read-only content.
 * - User storage is the player's data: save games, settings and so on.
 *   It's opened when the game is ready to read or write, and closed when
 *   it's done, which is when some platforms commit what was written.
 *
 * The functions, types and behavior are those of SDL 3's SDL_storage.h,
 * so code written for one works with the other, with these differences:
 *
 * - Functions that return `bool` in SDL 3 return SDL_bool, with the same
 *   meaning: SDL_TRUE on success, SDL_FALSE on failure.
 * - SDL 2 has no properties, so `props` is a reserved Uint32 (pass 0).
 * - The path types SDL 3 has in SDL_filesystem.h (SDL_PathInfo and so on)
 *   are here, since only storage uses them in SDL 2.
 *
 * It adds what SDL 3 doesn't have: save slots, the platform's own save and
 * load dialogs, the information the platform shows with a save, and
 * copying between storage and an ordinary folder. See
 * SDL_OpenUserStorageSlot().
 *
 * By default, title storage is the files under SDL_GetBasePath(), and user
 * storage the files under SDL_GetPrefPath(). On the PS3, user storage is
 * the system's save data instead; see README.PS3.
 *
 * Example:
 *
 * ```c
 * void ReadSave(void)
 * {
 *     SDL_Storage *user = SDL_OpenUserStorage("libsdl", "Storage Example", 0);
 *     Uint64 saveLen = 0;
 *
 *     if (user == NULL) {
 *         // Something bad happened!
 *         return;
 *     }
 *     while (!SDL_StorageReady(user)) {
 *         SDL_Delay(1);
 *     }
 *
 *     if (SDL_GetStorageFileSize(user, "save0.sav", &saveLen) && saveLen > 0) {
 *         void *dst = SDL_malloc(saveLen);
 *         if (SDL_ReadStorageFile(user, "save0.sav", dst, saveLen)) {
 *             // A bunch of stuff happens here
 *         } else {
 *             // Something bad happened!
 *         }
 *         SDL_free(dst);
 *     }
 *
 *     SDL_CloseStorage(user);
 * }
 *
 * void WriteSave(const void *saveData, Uint64 saveLen)
 * {
 *     SDL_Storage *user = SDL_OpenUserStorage("libsdl", "Storage Example", 0);
 *
 *     if (user == NULL) {
 *         // Something bad happened!
 *         return;
 *     }
 *     while (!SDL_StorageReady(user)) {
 *         SDL_Delay(1);
 *     }
 *
 *     if (!SDL_WriteStorageFile(user, "save0.sav", saveData, saveLen)) {
 *         // Something bad happened!
 *     }
 *
 *     // Some platforms only save when the storage is closed
 *     if (!SDL_CloseStorage(user)) {
 *         // Something bad happened!
 *     }
 * }
 * ```
 *
 * ## Notes on valid paths
 *
 * All paths in the Storage API use Unix-style path separators ('/'). Using a
 * different path separator will not work, even if the underlying platform
 * would otherwise accept it. This is to keep code using the Storage API
 * portable between platforms and Storage implementations and simplify app
 * code.
 *
 * Paths with relative directories ("." and "..") are forbidden by the Storage
 * API.
 *
 * All valid UTF-8 strings (discounting the NULL terminator character and the
 * '/' path separator) are usable for filenames, however, an underlying
 * Storage implementation may not support particularly strange sequences and
 * refuse to create files with those names, etc.
 */

#ifndef SDL_storage_h_
#define SDL_storage_h_

#include "SDL_stdinc.h"
#include "SDL_error.h"

#include "begin_code.h"
/* Set up for C function definitions, even when using C++ */
#ifdef __cplusplus
extern "C" {
#endif

/**
 * A comma-separated list of the title storage implementations to try, in
 * order. "generic" is the only one.
 *
 * This hint should be set before a title storage is opened.
 */
#define SDL_HINT_STORAGE_TITLE_DRIVER "SDL_STORAGE_TITLE_DRIVER"

/**
 * A comma-separated list of the user storage implementations to try, in
 * order: "ps3" (the PS3's save data) and "generic" (files under
 * SDL_GetPrefPath()).
 *
 * This hint should be set before a user storage is opened.
 */
#define SDL_HINT_STORAGE_USER_DRIVER "SDL_STORAGE_USER_DRIVER"

/**
 * The icon to save with user storage, on platforms that show one with
 * saves, as the path of a PNG file. A relative path is relative to
 * SDL_GetBasePath().
 *
 * On the PS3, it's a 320x176 PNG, and by default it's the game's
 * ICON0.PNG.
 *
 * The icon is read when the storage is saved, so it can be set for each
 * save.
 */
#define SDL_HINT_STORAGE_ICON "SDL_STORAGE_ICON"

/**
 * The PS3's save data can be "protected": encrypted and signed by the
 * system, so it can't be read or changed elsewhere. This hint is the key,
 * as 32 hexadecimal digits, which turns that on. Without it, the save data
 * isn't protected.
 *
 * Sony's rules require protection for data that affects trophies. Keep the
 * key the same for the life of the game: saves written with one key can't
 * be read with another, or without it.
 */
#define SDL_HINT_PS3_SAVEDATA_SECUREFILEID "SDL_PS3_SAVEDATA_SECUREFILEID"

/**
 * Whether the PS3 shows its "saving" indicator while user storage is saved
 * without a dialog.
 *
 * - "0": No indicator.
 * - "1": The system's indicator, in the bottom right corner. (default)
 *
 * This hint is read when the storage is saved.
 */
#define SDL_HINT_PS3_SAVEDATA_INDICATOR "SDL_PS3_SAVEDATA_INDICATOR"

/**
 * A point in time, in nanoseconds since the Unix epoch.
 */
typedef Sint64 SDL_Time;

/**
 * Types of filesystem entries.
 *
 * Note that there may be other sorts of items on a filesystem: devices,
 * symlinks, named pipes, etc. They are currently reported as
 * SDL_PATHTYPE_OTHER.
 *
 * \sa SDL_PathInfo
 */
typedef enum SDL_PathType
{
    SDL_PATHTYPE_NONE,      /**< path does not exist */
    SDL_PATHTYPE_FILE,      /**< a normal file */
    SDL_PATHTYPE_DIRECTORY, /**< a directory */
    SDL_PATHTYPE_OTHER      /**< something completely different like a device node (not a symlink, those are always followed) */
} SDL_PathType;

/**
 * Information about a path on the filesystem.
 *
 * \sa SDL_GetStoragePathInfo
 */
typedef struct SDL_PathInfo
{
    SDL_PathType type;      /**< the path type */
    Uint64 size;            /**< the file size in bytes */
    SDL_Time create_time;   /**< the time when the path was created */
    SDL_Time modify_time;   /**< the last time the path was modified */
    SDL_Time access_time;   /**< the last time the path was read */
} SDL_PathInfo;

/**
 * Flags for path matching.
 *
 * \sa SDL_GlobStorageDirectory
 */
typedef Uint32 SDL_GlobFlags;

#define SDL_GLOB_CASEINSENSITIVE (1u << 0)

/**
 * Possible results from an enumeration callback.
 *
 * \sa SDL_EnumerateDirectoryCallback
 */
typedef enum SDL_EnumerationResult
{
    SDL_ENUM_CONTINUE,   /**< Value that requests that enumeration continue. */
    SDL_ENUM_SUCCESS,    /**< Value that requests that enumeration stop, successfully. */
    SDL_ENUM_FAILURE     /**< Value that requests that enumeration stop, as a failure. */
} SDL_EnumerationResult;

/**
 * Callback for directory enumeration.
 *
 * Enumeration of directory entries will continue until either all entries
 * have been provided to the callback, or the callback has requested a stop
 * through its return value.
 *
 * Returning SDL_ENUM_CONTINUE will let enumeration proceed, calling the
 * callback with further entries. SDL_ENUM_SUCCESS and SDL_ENUM_FAILURE will
 * terminate the enumeration early, and dictate the return value of the
 * enumeration function itself.
 *
 * `dirname` is guaranteed to end with a path separator ('/' in storage), or
 * to be empty at the root of a storage container.
 *
 * \param userdata an app-controlled pointer that is passed to the callback.
 * \param dirname the directory that is being enumerated.
 * \param fname the next entry in the enumeration.
 * \returns how the enumeration should proceed.
 *
 * \sa SDL_EnumerateStorageDirectory
 */
typedef SDL_EnumerationResult (SDLCALL *SDL_EnumerateDirectoryCallback)(void *userdata, const char *dirname, const char *fname);

/**
 * Function interface for SDL_Storage.
 *
 * Apps that want to supply a custom implementation of SDL_Storage will fill
 * in all the functions in this struct, and then pass it to SDL_OpenStorage to
 * create a custom SDL_Storage object.
 *
 * It is not usually necessary to do this; SDL provides standard
 * implementations for many things you might expect to do with an SDL_Storage.
 *
 * This structure should be initialized using SDL_INIT_INTERFACE()
 *
 * \sa SDL_INIT_INTERFACE
 */
typedef struct SDL_StorageInterface
{
    /* The version of this interface */
    Uint32 version;

    /* Called when the storage is closed */
    SDL_bool (SDLCALL *close)(void *userdata);

    /* Optional, returns whether the storage is currently ready for access */
    SDL_bool (SDLCALL *ready)(void *userdata);

    /* Enumerate a directory, optional for write-only storage */
    SDL_bool (SDLCALL *enumerate)(void *userdata, const char *path, SDL_EnumerateDirectoryCallback callback, void *callback_userdata);

    /* Get path information, optional for write-only storage */
    SDL_bool (SDLCALL *info)(void *userdata, const char *path, SDL_PathInfo *info);

    /* Read a file from storage, optional for write-only storage */
    SDL_bool (SDLCALL *read_file)(void *userdata, const char *path, void *destination, Uint64 length);

    /* Write a file to storage, optional for read-only storage */
    SDL_bool (SDLCALL *write_file)(void *userdata, const char *path, const void *source, Uint64 length);

    /* Create a directory, optional for read-only storage */
    SDL_bool (SDLCALL *mkdir)(void *userdata, const char *path);

    /* Remove a file or empty directory, optional for read-only storage */
    SDL_bool (SDLCALL *remove)(void *userdata, const char *path);

    /* Rename a path, optional for read-only storage */
    SDL_bool (SDLCALL *rename)(void *userdata, const char *oldpath, const char *newpath);

    /* Copy a file, optional for read-only storage */
    SDL_bool (SDLCALL *copy)(void *userdata, const char *oldpath, const char *newpath);

    /* Get the space remaining, optional for read-only storage */
    Uint64 (SDLCALL *space_remaining)(void *userdata);
} SDL_StorageInterface;

/* Check the size of SDL_StorageInterface
 *
 * If this assert fails, either the compiler is padding to an unexpected size,
 * or the interface has been updated and this should be updated to match and
 * the code using this interface should be updated to handle the old version.
 */
SDL_COMPILE_TIME_ASSERT(SDL_StorageInterface_SIZE,
    (sizeof(void *) == 4 && sizeof(SDL_StorageInterface) == 48) ||
    (sizeof(void *) == 8 && sizeof(SDL_StorageInterface) == 96));

#ifndef SDL_INIT_INTERFACE
/**
 * A macro to initialize an SDL interface.
 *
 * This macro will initialize an SDL interface structure and should be called
 * before you fill out the fields with your implementation.
 *
 * You can use it like this:
 *
 * ```c
 * SDL_StorageInterface iface;
 *
 * SDL_INIT_INTERFACE(&iface);
 *
 * // Fill in the interface function pointers with your implementation
 * iface.close = ...
 *
 * storage = SDL_OpenStorage(&iface, NULL);
 * ```
 *
 * If you are using designated initializers, you can use the size of the
 * interface as the version, e.g.
 *
 * ```c
 * SDL_StorageInterface iface = {
 *     .version = sizeof(iface),
 *     .close = ...
 * };
 * ```
 *
 * \sa SDL_StorageInterface
 */
#define SDL_INIT_INTERFACE(iface)               \
    do {                                        \
        SDL_zerop(iface);                       \
        (iface)->version = sizeof(*(iface));    \
    } while (0)
#endif

/**
 * An abstract interface for filesystem access.
 *
 * This is an opaque datatype. One can create this object using standard SDL
 * functions like SDL_OpenTitleStorage or SDL_OpenUserStorage, etc, or create
 * an object with a custom implementation using SDL_OpenStorage.
 */
typedef struct SDL_Storage SDL_Storage;

/**
 * Opens up a read-only container for the application's filesystem.
 *
 * By default, SDL_OpenTitleStorage uses the generic storage implementation.
 * When the path override is not provided, the generic implementation will use
 * the output of SDL_GetBasePath as the base path.
 *
 * \param override a path to override the backend's default title root.
 * \param props reserved, must be 0.
 * \returns a title storage container on success or NULL on failure; call
 *          SDL_GetError() for more information.
 *
 * \sa SDL_CloseStorage
 * \sa SDL_GetStorageFileSize
 * \sa SDL_OpenUserStorage
 * \sa SDL_ReadStorageFile
 */
extern DECLSPEC SDL_Storage * SDLCALL SDL_OpenTitleStorage(const char *override, Uint32 props);

/**
 * Opens up a container for a user's unique read/write filesystem.
 *
 * While title storage can generally be kept open throughout runtime, user
 * storage should only be opened when the client is ready to read/write files.
 * This allows the backend to properly batch file operations and flush them
 * when the container has been closed; ensuring safe and optimal save I/O.
 *
 * On the PS3, this is the save data slot "DATA" (see
 * SDL_OpenUserStorageSlot()). It's loaded when it's opened, and saved when
 * it's closed if anything was changed.
 *
 * \param org the name of your organization.
 * \param app the name of your application.
 * \param props reserved, must be 0.
 * \returns a user storage container on success or NULL on failure; call
 *          SDL_GetError() for more information.
 *
 * \sa SDL_CloseStorage
 * \sa SDL_GetStorageFileSize
 * \sa SDL_GetStorageSpaceRemaining
 * \sa SDL_OpenTitleStorage
 * \sa SDL_OpenUserStorageSlot
 * \sa SDL_ReadStorageFile
 * \sa SDL_StorageReady
 * \sa SDL_WriteStorageFile
 */
extern DECLSPEC SDL_Storage * SDLCALL SDL_OpenUserStorage(const char *org, const char *app, Uint32 props);

/**
 * Opens up a container for local filesystem storage.
 *
 * This is provided for development and tools. Portable applications should
 * use SDL_OpenTitleStorage() for access to game data and
 * SDL_OpenUserStorage() for access to user data.
 *
 * \param path the base path prepended to all storage paths, or NULL for no
 *             base path.
 * \returns a filesystem storage container on success or NULL on failure; call
 *          SDL_GetError() for more information.
 *
 * \sa SDL_CloseStorage
 * \sa SDL_GetStorageFileSize
 * \sa SDL_GetStorageSpaceRemaining
 * \sa SDL_OpenTitleStorage
 * \sa SDL_OpenUserStorage
 * \sa SDL_ReadStorageFile
 * \sa SDL_WriteStorageFile
 */
extern DECLSPEC SDL_Storage * SDLCALL SDL_OpenFileStorage(const char *path);

/**
 * Opens up a container using a client-provided storage interface.
 *
 * Applications do not need to use this function unless they are providing
 * their own SDL_Storage implementation. If you just need an SDL_Storage, you
 * should use the built-in implementations in SDL, like SDL_OpenTitleStorage()
 * or SDL_OpenUserStorage().
 *
 * This function makes a copy of `iface` and the caller does not need to keep
 * it around after this call.
 *
 * \param iface the interface that implements this storage, initialized using
 *              SDL_INIT_INTERFACE().
 * \param userdata the pointer that will be passed to the interface functions.
 * \returns a storage container on success or NULL on failure; call
 *          SDL_GetError() for more information.
 *
 * \sa SDL_CloseStorage
 * \sa SDL_GetStorageFileSize
 * \sa SDL_GetStorageSpaceRemaining
 * \sa SDL_INIT_INTERFACE
 * \sa SDL_ReadStorageFile
 * \sa SDL_StorageReady
 * \sa SDL_WriteStorageFile
 */
extern DECLSPEC SDL_Storage * SDLCALL SDL_OpenStorage(const SDL_StorageInterface *iface, void *userdata);

/**
 * Closes and frees a storage container.
 *
 * For user storage, this is when some platforms save what was written. On
 * the PS3, this is when the save data is written, and when the save dialog
 * is shown for SDL_STORAGE_SLOT_DIALOG_SAVE; if the player cancels it, this
 * returns SDL_FALSE.
 *
 * \param storage a storage container to close.
 * \returns SDL_TRUE if the container was freed with no errors, SDL_FALSE
 *          otherwise; call SDL_GetError() for more information. Even if the
 *          function returns an error, the container data will be freed; the
 *          error is only for informational purposes.
 *
 * \sa SDL_OpenFileStorage
 * \sa SDL_OpenStorage
 * \sa SDL_OpenTitleStorage
 * \sa SDL_OpenUserStorage
 */
extern DECLSPEC SDL_bool SDLCALL SDL_CloseStorage(SDL_Storage *storage);

/**
 * Checks if the storage container is ready to use.
 *
 * This function should be called in regular intervals until it returns true -
 * however, it is not recommended to spinwait on this call, as the backend may
 * depend on a synchronous message loop. You might instead poll this in your
 * game's main loop while processing events and drawing a loading screen.
 *
 * \param storage a storage container to query.
 * \returns SDL_TRUE if the container is ready, SDL_FALSE otherwise.
 */
extern DECLSPEC SDL_bool SDLCALL SDL_StorageReady(SDL_Storage *storage);

/**
 * Query the size of a file within a storage container.
 *
 * \param storage a storage container to query.
 * \param path the relative path of the file to query.
 * \param length a pointer to be filled with the file's length.
 * \returns SDL_TRUE if the file could be queried or SDL_FALSE on failure;
 *          call SDL_GetError() for more information.
 *
 * \sa SDL_ReadStorageFile
 * \sa SDL_StorageReady
 */
extern DECLSPEC SDL_bool SDLCALL SDL_GetStorageFileSize(SDL_Storage *storage, const char *path, Uint64 *length);

/**
 * Synchronously read a file from a storage container into a client-provided
 * buffer.
 *
 * The value of `length` must match the length of the file exactly; call
 * SDL_GetStorageFileSize() to get this value. This behavior may be relaxed in
 * a future release.
 *
 * \param storage a storage container to read from.
 * \param path the relative path of the file to read.
 * \param destination a client-provided buffer to read the file into.
 * \param length the length of the destination buffer.
 * \returns SDL_TRUE if the file was read or SDL_FALSE on failure; call
 *          SDL_GetError() for more information.
 *
 * \sa SDL_GetStorageFileSize
 * \sa SDL_StorageReady
 * \sa SDL_WriteStorageFile
 */
extern DECLSPEC SDL_bool SDLCALL SDL_ReadStorageFile(SDL_Storage *storage, const char *path, void *destination, Uint64 length);

/**
 * Synchronously write a file from client memory into a storage container.
 *
 * \param storage a storage container to write to.
 * \param path the relative path of the file to write.
 * \param source a client-provided buffer to write from.
 * \param length the length of the source buffer.
 * \returns SDL_TRUE if the file was written or SDL_FALSE on failure; call
 *          SDL_GetError() for more information.
 *
 * \sa SDL_GetStorageSpaceRemaining
 * \sa SDL_ReadStorageFile
 * \sa SDL_StorageReady
 */
extern DECLSPEC SDL_bool SDLCALL SDL_WriteStorageFile(SDL_Storage *storage, const char *path, const void *source, Uint64 length);

/**
 * Create a directory in a writable storage container.
 *
 * \param storage a storage container.
 * \param path the path of the directory to create.
 * \returns SDL_TRUE on success or SDL_FALSE on failure; call SDL_GetError()
 *          for more information.
 *
 * \sa SDL_StorageReady
 */
extern DECLSPEC SDL_bool SDLCALL SDL_CreateStorageDirectory(SDL_Storage *storage, const char *path);

/**
 * Enumerate a directory in a storage container through a callback function.
 *
 * This function provides every directory entry through an app-provided
 * callback, called once for each directory entry, until all results have been
 * provided or the callback returns either SDL_ENUM_SUCCESS or
 * SDL_ENUM_FAILURE.
 *
 * This will return SDL_FALSE if there was a system problem in general, or if
 * a callback returns SDL_ENUM_FAILURE. A successful return means a callback
 * returned SDL_ENUM_SUCCESS to halt enumeration, or all directory entries
 * were enumerated.
 *
 * If `path` is NULL, this is treated as a request to enumerate the root of
 * the storage container's tree. An empty string also works for this.
 *
 * \param storage a storage container.
 * \param path the path of the directory to enumerate, or NULL for the root.
 * \param callback a function that is called for each entry in the directory.
 * \param userdata a pointer that is passed to `callback`.
 * \returns SDL_TRUE on success or SDL_FALSE on failure; call SDL_GetError()
 *          for more information.
 *
 * \sa SDL_StorageReady
 */
extern DECLSPEC SDL_bool SDLCALL SDL_EnumerateStorageDirectory(SDL_Storage *storage, const char *path, SDL_EnumerateDirectoryCallback callback, void *userdata);

/**
 * Remove a file or an empty directory in a writable storage container.
 *
 * \param storage a storage container.
 * \param path the path to remove from the filesystem.
 * \returns SDL_TRUE on success or SDL_FALSE on failure; call SDL_GetError()
 *          for more information.
 *
 * \sa SDL_StorageReady
 */
extern DECLSPEC SDL_bool SDLCALL SDL_RemoveStoragePath(SDL_Storage *storage, const char *path);

/**
 * Rename a file or directory in a writable storage container.
 *
 * \param storage a storage container.
 * \param oldpath the old path.
 * \param newpath the new path.
 * \returns SDL_TRUE on success or SDL_FALSE on failure; call SDL_GetError()
 *          for more information.
 *
 * \sa SDL_StorageReady
 */
extern DECLSPEC SDL_bool SDLCALL SDL_RenameStoragePath(SDL_Storage *storage, const char *oldpath, const char *newpath);

/**
 * Copy a file in a writable storage container.
 *
 * \param storage a storage container.
 * \param oldpath the old path.
 * \param newpath the new path.
 * \returns SDL_TRUE on success or SDL_FALSE on failure; call SDL_GetError()
 *          for more information.
 *
 * \sa SDL_StorageReady
 */
extern DECLSPEC SDL_bool SDLCALL SDL_CopyStorageFile(SDL_Storage *storage, const char *oldpath, const char *newpath);

/**
 * Get information about a filesystem path in a storage container.
 *
 * \param storage a storage container.
 * \param path the path to query.
 * \param info a pointer filled in with information about the path, or NULL to
 *             check for the existence of a file.
 * \returns SDL_TRUE on success or SDL_FALSE if the file doesn't exist, or
 *          another failure; call SDL_GetError() for more information.
 *
 * \sa SDL_StorageReady
 */
extern DECLSPEC SDL_bool SDLCALL SDL_GetStoragePathInfo(SDL_Storage *storage, const char *path, SDL_PathInfo *info);

/**
 * Queries the remaining space in a storage container.
 *
 * \param storage a storage container to query.
 * \returns the amount of remaining space, in bytes.
 *
 * \sa SDL_StorageReady
 * \sa SDL_WriteStorageFile
 */
extern DECLSPEC Uint64 SDLCALL SDL_GetStorageSpaceRemaining(SDL_Storage *storage);

/**
 * Enumerate a directory tree, filtered by pattern, and return a list.
 *
 * Files are filtered out if they don't match the string in `pattern`, which
 * may contain wildcard characters `*` (match everything) and `?` (match one
 * character). If pattern is NULL, no filtering is done and all results are
 * returned. Subdirectories are permitted, and are specified with a path
 * separator of '/'. Wildcard characters `*` and `?` never match a path
 * separator.
 *
 * `flags` may be set to SDL_GLOB_CASEINSENSITIVE to make the pattern matching
 * case-insensitive. Unlike SDL 3, which folds all of Unicode, only the
 * letters A to Z are matched regardless of case.
 *
 * The returned array is always NULL-terminated, for your iterating
 * convenience, but if `count` is non-NULL, on return it will contain the
 * number of items in the array, not counting the NULL terminator.
 *
 * If `path` is NULL, this is treated as a request to enumerate the root of
 * the storage container's tree. An empty string also works for this.
 *
 * \param storage a storage container.
 * \param path the path of the directory to enumerate, or NULL for the root.
 * \param pattern the pattern that files in the directory must match. Can be
 *                NULL.
 * \param flags `SDL_GLOB_*` bitflags that affect this search.
 * \param count on return, will be set to the number of items in the returned
 *              array. Can be NULL.
 * \returns an array of strings on success or NULL on failure; call
 *          SDL_GetError() for more information. The caller should pass the
 *          returned pointer to SDL_free when done with it. This is a single
 *          allocation that should be freed with SDL_free() when it is no
 *          longer needed.
 */
extern DECLSPEC char ** SDLCALL SDL_GlobStorageDirectory(SDL_Storage *storage, const char *path, const char *pattern, SDL_GlobFlags flags, int *count);


/* Additions, which SDL 3 doesn't have */

/**
 * Flags for SDL_OpenUserStorageSlot(), for the platform's own save and load
 * user interface. Platforms that don't have one fail to open the slot with
 * these; SDL_HasStorageSlotDialogs() tells whether they're available.
 */
#define SDL_STORAGE_SLOT_CONFIRM_LOAD   0x00000001u /**< ask the player before loading the slot when it's opened; declining fails the open */
#define SDL_STORAGE_SLOT_CONFIRM_SAVE   0x00000002u /**< ask the player before saving the slot when it's closed; declining fails the close */
#define SDL_STORAGE_SLOT_DIALOG_LOAD    0x00000004u /**< the player picks the slot to load in the platform's list of saves when it's opened */
#define SDL_STORAGE_SLOT_DIALOG_SAVE    0x00000008u /**< the player picks the slot to save to in the platform's list of saves when it's closed */

/**
 * Opens one of the game's save slots, as user storage.
 *
 * A slot is a separate save of the game: a save game, the game's settings,
 * and so on. On the PS3, each slot is a save data entry, which the XMB
 * lists with its icon (see SDL_HINT_STORAGE_ICON) and the text given to
 * SDL_SetStorageSaveInfo(). Elsewhere, it's a folder in the storage
 * SDL_OpenUserStorage() opens, which is where a game finds it.
 *
 * The slot is loaded when it's opened, and saved when it's closed with
 * SDL_CloseStorage() if anything was changed. A slot that doesn't exist
 * yet opens empty.
 *
 * Slot names are up to 16 letters, digits, underscores and hyphens. Some
 * platforms ignore their case, so names that differ only in case are the
 * same slot there.
 *
 * Without flags, nothing is shown to the player, except that some
 * platforms show that a save is in progress, and the platform's own error
 * messages when there's a problem (as the PS3 must). The flags ask for the
 * platform's own save and load screens:
 *
 * - SDL_STORAGE_SLOT_CONFIRM_LOAD and SDL_STORAGE_SLOT_CONFIRM_SAVE ask the
 *   player to confirm before loading or saving this slot.
 * - SDL_STORAGE_SLOT_DIALOG_LOAD shows the game's saves whose slot names
 *   start with `slot` (or "SAVE" if `slot` is NULL), and the player picks
 *   one to load. If the player cancels, the open fails.
 * - SDL_STORAGE_SLOT_DIALOG_SAVE opens an empty storage. When it's closed,
 *   the same list is shown, with an entry for a new save, and the player
 *   picks where to save. A new save is named `slot` and a number. If the
 *   player cancels, nothing is saved and the close fails.
 * - Both together load the slot the player picks, and save to the slot
 *   the player picks then.
 *
 * SDL_GetStorageSlot() tells which slot the player picked.
 *
 * \param org the name of your organization.
 * \param app the name of your application.
 * \param slot the name of the slot, or, for the dialogs, the start of the
 *             names of the slots to show.
 * \param flags 0, or SDL_STORAGE_SLOT_* flags.
 * \returns a user storage container on success or NULL on failure; call
 *          SDL_GetError() for more information.
 *
 * \sa SDL_CloseStorage
 * \sa SDL_GetStorageSlot
 * \sa SDL_HasStorageSlotDialogs
 * \sa SDL_OpenUserStorage
 * \sa SDL_SetStorageSaveInfo
 */
extern DECLSPEC SDL_Storage * SDLCALL SDL_OpenUserStorageSlot(const char *org, const char *app, const char *slot, Uint32 flags);

/**
 * Tells whether the platform has its own save and load screens, for the
 * SDL_STORAGE_SLOT_* flags to SDL_OpenUserStorageSlot(). Where it doesn't,
 * the game shows its own, if it has any.
 *
 * \returns SDL_TRUE if the platform has save and load screens, SDL_FALSE
 *          otherwise.
 *
 * \sa SDL_OpenUserStorageSlot
 */
extern DECLSPEC SDL_bool SDLCALL SDL_HasStorageSlotDialogs(void);

/**
 * Get the name of the slot a storage container is for.
 *
 * \param storage a storage container from SDL_OpenUserStorageSlot().
 * \returns the slot's name, or NULL if the storage isn't for a slot, or the
 *          player hasn't picked one yet. It's valid until the storage is
 *          closed.
 *
 * \sa SDL_OpenUserStorageSlot
 */
extern DECLSPEC const char * SDLCALL SDL_GetStorageSlot(SDL_Storage *storage);

/**
 * Set the information platforms show with a save, for the next time the
 * storage is saved.
 *
 * On the PS3, the XMB and the save dialogs show the title, the subtitle
 * under it, and the details when the save is selected. By default, the
 * title is the game's title, and the rest is empty. Platforms that don't
 * show this information ignore it.
 *
 * \param storage a user storage container.
 * \param title the title, or NULL for the game's title.
 * \param subtitle the subtitle, such as where the player saved, or NULL.
 * \param detail more about the save, such as the time played, or NULL.
 * \returns SDL_TRUE on success or SDL_FALSE on failure; call SDL_GetError()
 *          for more information.
 *
 * \sa SDL_OpenUserStorageSlot
 */
extern DECLSPEC SDL_bool SDLCALL SDL_SetStorageSaveInfo(SDL_Storage *storage, const char *title, const char *subtitle, const char *detail);

/**
 * Copy a folder of ordinary files, and the folders in it, into a storage
 * container.
 *
 * This is for games that write their saves with ordinary file functions:
 * they can write them to a folder, such as one in SDL_GetPrefPath(), and
 * then copy it into user storage, and back with
 * SDL_CopyStorageToFolder().
 *
 * \param storage a writable storage container.
 * \param folder the path of the folder to copy.
 * \param path the folder in the storage to copy it to, or NULL for the root.
 * \returns SDL_TRUE on success or SDL_FALSE on failure; call SDL_GetError()
 *          for more information.
 *
 * \sa SDL_CopyStorageToFolder
 */
extern DECLSPEC SDL_bool SDLCALL SDL_CopyFolderToStorage(SDL_Storage *storage, const char *folder, const char *path);

/**
 * Copy a folder in a storage container, and the folders in it, to a folder
 * of ordinary files, creating it if needed.
 *
 * \param storage a storage container.
 * \param path the folder in the storage to copy, or NULL for the root.
 * \param folder the path of the folder to copy it to.
 * \returns SDL_TRUE on success or SDL_FALSE on failure; call SDL_GetError()
 *          for more information.
 *
 * \sa SDL_CopyFolderToStorage
 */
extern DECLSPEC SDL_bool SDLCALL SDL_CopyStorageToFolder(SDL_Storage *storage, const char *path, const char *folder);

/* Ends C function definitions when using C++ */
#ifdef __cplusplus
}
#endif
#include "close_code.h"

#endif /* SDL_storage_h_ */

/* vi: set ts=4 sw=4 expandtab: */
