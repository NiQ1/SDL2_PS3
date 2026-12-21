# SDL_storage.h in this SDL2 fork: what was backported from SDL3, and what was added

This is a record for whoever ports SDL3 to the PS3 or the Xbox 360, or
merges SDL3 code into this tree. It says what each file came from, how it
differs from SDL3, and what to keep and what to drop when SDL3's own
code is available.

This file covers storage only. Other fork changes to SDL's own code that
SDL3 needs reworked are listed under "Merging SDL3" at the end of
`README.PS3`; find them all with `git grep -n "SDL3-MERGE"`.

The reference is SDL3 tag `release-3.4.22`
(commit 4efb4a0d95e8187a77f2574d197e6843e483c5bf). Diff each file below
against that tag's file to see the exact changes.

## The general approach

- The public API is SDL3's `SDL_storage.h`, with the same function names
  and arguments, so that game code can move to SDL3 unchanged. Our
  additions are marked "Additions, which SDL 3 doesn't have" at the end of
  the header.
- On platforms other than the consoles, the backend is SDL3's generic one
  (files under the base path and pref path), on top of SDL3's filesystem
  operations ("fsops").
- The PS3 and Xbox 360 backends plug in through SDL3's own hook for private
  console backends: `SDL_STORAGE_PRIVATE` and `PRIVATE_userbootstrap`.
  Shared code never mentions the consoles.
- The code is C89, so that the Xbox 360's VS2010 compiler accepts it:
  declarations at the top of blocks, `/* */` comments and no `bool`.

## Changes made in every ported file (mechanical SDL3 to SDL2)

| SDL3 | Here |
|------|------|
| `bool`, `true`, `false` | `SDL_bool`, `SDL_TRUE`, `SDL_FALSE`. The meaning is the same as SDL3: true is success. |
| `return SDL_SetError(...)`, which returns false | `SDL_SetError(...); return SDL_FALSE;`, because SDL2's returns -1 |
| `SDL_PropertiesID props` | `Uint32 props`; pass 0 |
| `SDL_IOStream`, `SDL_IOFromFile` and the like | `SDL_RWops`, `SDL_RWFromFile` and the like |
| `SDL_GetBasePath()` returns const | SDL2's returns an allocated copy, which the caller frees |
| `SDL_IOFromDynamicMem` (in glob) | a small growable buffer (`GlobAddString`) |
| `#include "SDL_internal.h"` | `#include "../SDL_internal.h"` and the like |
| `//` comments | `/* */` |

When SDL3 itself is used, all of these go away: take SDL3's files as they
are.

## Files

### Ported from SDL3 (take SDL3's version when porting SDL3)

| File here | SDL3 file | Differences beyond the mechanical ones |
|-----------|-----------|----------------------------------------|
| `include/SDL_storage.h` | `include/SDL3/SDL_storage.h` | It also holds things SDL3 keeps elsewhere: `SDL_Time` (in SDL3's `SDL_stdinc.h`); `SDL_PathType`, `SDL_PathInfo`, `SDL_GlobFlags`, `SDL_EnumerationResult` and `SDL_EnumerateDirectoryCallback` (in SDL3's `SDL_filesystem.h`); and `SDL_HINT_STORAGE_TITLE_DRIVER` and `SDL_HINT_STORAGE_USER_DRIVER` (in SDL3's `SDL_hints.h`). In SDL3, drop these copies, or they're defined twice. The `SDL_StorageInterface` function pointers return `SDL_bool`. It also has the additions listed in the next section. |
| `src/storage/SDL_storage.c` | same path | The `SDL_Storage` struct has a third member, `slot_iface`. `SDL_OpenStorage()` calls `SDL_OpenStorageWithSlot()`. Driver selection is in a helper, `GetUserStorageDriver()`. There's no Steam backend. `SDL_OpenUserStorage()` stops at a driver with `no_fallback` (see below), and keeps the driver's error instead of replacing it with "not available" when a driver was found. All of the additions are after `SDL_GlobStorageDirectory()`. |
| `src/storage/SDL_sysstorage.h` | same path | It adds `SDL_StorageSlotInterface`. `UserStorageBootStrap` has three more members: `create_slot`, `has_slot_dialogs` and `no_fallback`. It adds `SDL_OpenStorageWithSlot()` and `SDL_STORAGE_SLOT_NAME_MAX` (16). |
| `src/storage/generic/SDL_genericstorage.c` | same path | Callbacks are `SDLCALL`. The Windows trailing-separator handling is under `SDL_FSOPS_WINDOWS`. A write checks `SDL_RWclose()`. It adds `GENERIC_User_CreateSlot()`, under which a slot is a folder `<pref path>/<slot>/` and any flag fails as unsupported, and `GENERIC_slot_iface`. |
| `src/filesystem/SDL_filesystem.c` | same path | It has only the fsops wrappers and glob. SDL2 keeps `SDL_GetBasePath()` and `SDL_GetPrefPath()` in the per-platform `SDL_sysfilesystem.c` files, so SDL3's `SDL_GetBasePath`, `SDL_GetPrefPath`, `SDL_GetUserFolder`, `SDL_GetExeName`, `SDL_GlobDirectory` and `SDL_Init/QuitFilesystem` aren't here. Glob's case folding is ASCII only, where SDL3's is Unicode. |
| `src/filesystem/SDL_sysfilesystem.h` | same path | It picks `SDL_FSOPS_WINDOWS`, `SDL_FSOPS_POSIX` or `SDL_FSOPS_DUMMY` from SDL2's `SDL_FILESYSTEM_*` macros. In SDL3 the build config defines `SDL_FSOPS_*`. It also declares the internal SDL3-named functions (`SDL_RemovePath`, `SDL_CreateDirectory`, `SDL_GetPathInfo`, `SDL_EnumerateDirectory`, `SDL_CopyFile`, `SDL_RenamePath` and `SDL_GetCurrentDirectory`), which are public API in SDL3. |
| `src/filesystem/posix/SDL_sysfsops.c` | same path | Relative paths on Android and iOS go through an `SDL_SYS_AbsolutePath` helper. The Android asset fallbacks were dropped. Times are in seconds, except timespec on Apple. Copying uses `SDL_RWops`. It hasn't been built on Linux, macOS or Android. |
| `src/filesystem/windows/SDL_sysfsops.c` | same path | It has a local `SDL_TimeFromWindows`, and adds `SDL_SYS_GetCurrentDirectory`, which uses `GetCurrentDirectoryW` and turns `\` into `/`. |
| `src/filesystem/dummy/SDL_sysfsops.c` | same path | It's guarded by `SDL_FSOPS_DUMMY`. WinRT and the Xbox GDK use it for now. |

### Ours (keep them, and adapt them to SDL3 when porting)

| File | What it is |
|------|------------|
| `src/storage/ps3/SDL_ps3storage.c` | The PS3 backend, in save data. Guarded by `SDL_STORAGE_PRIVATE && __PS3__`. Its design is described below. |
| `src/filesystem/ps3/SDL_sysfsops.c` | PS3 fsops on POSIX-like calls. The type tests use `CELL_FS_S_IFMT`, `CELL_FS_S_IFDIR` and `CELL_FS_S_IFREG`, since there's no `S_ISDIR`. `GetCurrentDirectory` is the base path. Guarded by `SDL_FILESYSTEM_PS3`; in SDL3, give it its own `SDL_FSOPS_PS3`, or use `SDL_FSOPS_POSIX` with tweaks. |
| `src/filesystem/ps3/SDL_ps3filesystem.h` | Declares `PS3_GetBootInfo(&title_id, &title, &content_path)`. It's implemented in `src/filesystem/ps3/SDL_sysfilesystem.c`. |
| `PS3/teststorage/` | A test program, portable to the desktop and the Xbox 360. Without arguments it runs the automatic checks. The arguments `dialogsave`, `dialogload`, `confirmsave`, `confirmload` and `nokey` need a player. |
| `src/storage/xbox360/SDL_xbox360storage.c` | The Xbox 360 backend, in saved games (XContent). Guarded by `SDL_STORAGE_PRIVATE && __XBOX360__`. Its design is described below. |
| `src/filesystem/xbox360/SDL_sysfsops.c` | Xbox 360 fsops on the ANSI Win32 file functions, from SDL3's Windows ones. Paths go through `XBOX360_ConvertPath()`. `GetCurrentDirectory` is `game:\`. Guarded by `SDL_FILESYSTEM_XBOX360`; in SDL3, give it its own `SDL_FSOPS_XBOX360`. |
| `src/filesystem/xbox360/SDL_sysfilesystem.c` | `SDL_GetBasePath()` is `game:\`; `SDL_GetPrefPath()` fails. |
| `src/core/xbox360/SDL_xbox360.c` and `.h` | `XBOX360_ConvertPath()`: '/' to '\', and relative paths in `game:\`. `XBOX360_SetSystemUIFrameFunc()` and `XBOX360_SystemUIFrame()`: the renderer shows its last frame again while SDL waits for the system's screens, which the system only draws when a frame is shown. |
| `src/file/xbox360/SDL_rwopsxbox360.c` and `.h` | `XBOX360_FileOpen()`, `fopen()` with the path converted, like the 3DS's `N3DS_FileOpen()`. |
| `Xbox360/teststorage/` | Builds `PS3/teststorage/teststorage.c` for the Xbox 360, with a title ID. |

### Small edits to existing files

- `include/SDL_config_ps3.h`: `#define SDL_STORAGE_PRIVATE 1`.
- `include/SDL_config_xbox360.h`: `SDL_FILESYSTEM_XBOX360` instead of `SDL_FILESYSTEM_DUMMY`, and `SDL_STORAGE_PRIVATE`.
- `src/file/SDL_rwops.c`: on the Xbox 360, `SDL_RWFromFile()` calls `XBOX360_FileOpen()`, next to the 3DS's hook (6 lines).
- `src/render/xbox360/SDL_render_xbox360.c`: registers the frame function for the system's screens (Swap of the front buffer, keeping a frame in progress).
- `include/SDL.h`: includes `SDL_storage.h`.
- `src/video/ps3/SDL_PS3video.c` and `.h`:
  - `PS3_SetDisplayedBuffer()` records the calling thread;
  - `PS3_IsDisplayThread()` is new. The storage backend uses it to decide whether to present dialog frames itself or just wait.
- dynapi:
  - `SDL_dynapi_procs.h` and `SDL_dynapi_overrides.h` have 23 new entries, before the `__PS3__` SPURS block;
  - `SDL2.exports` has the same 23 functions.
  - In SDL3, its dynapi already has the 17 SDL3 functions; only our 6 additions need entries.
- Build files:
  - `CMakeLists.txt`, general sources: `src/filesystem/*.c`, `posix/*.c`, `dummy/SDL_sysfsops.c`, `src/storage/*.c` and `generic/*.c`.
  - `configure.ac` and `configure`: the same, plus `windows/SDL_sysfsops.c` (the `#SOURCES ... filesystem/*.c` line was uncommented).
  - `Android.mk`.
  - `VisualC`, `VisualC-GDK`, `VisualC-WinRT`, `PS3/SDL` and `Xbox360/SDL` projects and their filters.
  - Xcode and Watcom were not updated.
- `README.PS3`: the "Storage" notes.

## The additions to the API (not in SDL3)

These are in `SDL_storage.h`, after the SDL3 API:

- Flags:
  - `SDL_STORAGE_SLOT_CONFIRM_LOAD` 0x1
  - `SDL_STORAGE_SLOT_CONFIRM_SAVE` 0x2
  - `SDL_STORAGE_SLOT_DIALOG_LOAD` 0x4
  - `SDL_STORAGE_SLOT_DIALOG_SAVE` 0x8
- `SDL_OpenUserStorageSlot(org, app, slot, flags)`:
  - Slot names are up to 16 characters from `[A-Za-z0-9_-]`.
  - With the dialog flags, `slot` is a name prefix; NULL means "SAVE".
  - The generic backend fails if any flag is given.
- `SDL_HasStorageSlotDialogs(void)`
- `SDL_GetStorageSlot(storage)`
- `SDL_SetStorageSaveInfo(storage, title, subtitle, detail)`: NULL `title` means the game's title. Backends without the hook return true.
- `SDL_CopyFolderToStorage(storage, folder, path)` and `SDL_CopyStorageToFolder(storage, path, folder)`. Both are in `SDL_storage.c` and work with any backend. Storage paths use `/`.
- Hints:
  - `SDL_HINT_STORAGE_ICON`: a PNG, relative to the base path.
  - `SDL_HINT_PS3_SAVEDATA_SECUREFILEID`: 32 hex digits.
  - `SDL_HINT_PS3_SAVEDATA_INDICATOR`: "1" by default.

In an SDL3 port, the natural way to carry these over:
- keep the functions with the same names and signatures, changing `SDL_bool` to `bool`;
- add `slot_iface` to SDL3's `SDL_Storage`, and `create_slot`, `has_slot_dialogs` and `no_fallback` to its `UserStorageBootStrap`. If SDL3 has a Steam backend in the list, give it NULL, false and false;
- keep the `no_fallback` check in the driver loops of `SDL_OpenUserStorage()` and `SDL_OpenUserStorageSlot()`. Without it, SDL3 treats any NULL from a backend as "unavailable" and tries the next one. A failed or cancelled PS3 load then silently opens empty file storage in the pref path, and the real error is replaced. The devkit's `nokey` test caught this;
- add `GENERIC_User_CreateSlot` to SDL3's generic backend.

These are the only places where our code touches SDL3's own files. Resolve conflicts by taking SDL3's side and then reapplying these few additions.

## Behaviour choices that both backends must keep

- Writing a file, or renaming to a path, whose parent directory doesn't exist fails. This matches SDL3's generic backend. Only `SDL_CreateStorageDirectory()` creates parents. The PS3 backend first created them implicitly; running `teststorage` on Windows showed the mismatch.
- Removing a missing path succeeds. Removing a non-empty directory fails.
- A backend with `no_fallback` (the PS3's) that fails to open is final: no other backend is tried, and its error, such as "Cancelled", is what `SDL_GetError()` returns.
- Enumeration callbacks may change the storage. The PS3 backend works on a snapshot of the names for this reason.

## The PS3 backend's design (`src/storage/ps3/SDL_ps3storage.c`)

- **Slots:**
  - A slot is a save data directory `<title ID>-<SLOT in capitals>`. `SDL_OpenUserStorage()` uses the slot "DATA".
  - The dialog list shows the directories that start with `<title ID>-<prefix>`. A new save is the prefix plus the first free 4-digit number.
  - The title ID comes from `PS3_GetBootInfo()`; it's `SDL000000` under the debugger.
- **Packing:**
  - The whole tree is held in memory: entries of {path, data, size, is_dir, mtime}.
  - It's packed into one big-endian file: `"SDLS"`, version 1, a count, then for each entry {type u32, pathlen u32, size u64, mtime s64, path, data}.
  - The file is `SDLDATA.BIN` (NORMALFILE), or `SDLDATA.SEC` (SECUREFILE) when the key hint is set. Loading with the key also accepts a `.BIN` saved before; saving then deletes the other kind.
  - `ICON0.PNG` comes from the hint, or else from the game's `<content>/ICON0.PNG`.
- **Opening loads:**
  - no flag: `cellSaveDataAutoLoad2`;
  - CONFIRM_LOAD: `FixedLoad2`, with NOCONFIRM when the slot doesn't exist yet;
  - DIALOG_LOAD: `ListLoad2`;
  - DIALOG_SAVE alone loads nothing.
  - A slot that doesn't exist opens empty (OK_LAST from the status callback).
- **Closing saves**, if anything changed (`SetStorageSaveInfo` counts as a change):
  - `AutoSave2`, `FixedSave2` or `ListSave2`;
  - the status callback checks free space the way Sony's sample does.
- **Errors:**
  - Auto modes use `CELL_SAVEDATA_ERRDIALOG_ALWAYS`, as TRC requires. The system's error dialog waits for a button press.
  - Damaged data in the auto and confirm modes opens empty, and the next save uses `RECREATE_YES`. Damaged data from a dialog load fails the open.
- **Threading:**
  - The utility runs on a 64 KB worker thread.
  - On the thread that presents frames, the caller pumps `cellSysutilCheckCallback()` and presents the last frame through `PS3_Begin/Present/EndDialogFrames`, like the message box. It adds 30 frames after the dialog modes. On other threads it just waits.
- **Space remaining:** the free space reported at load, adjusted by the size change. It's `SDL_MAX_UINT64` before the first load. `cellFsGetFreeSize` isn't used, to avoid linking libfs.

## The Xbox 360 backend's design (`src/storage/xbox360/SDL_xbox360storage.c`)

- **Slots:** a slot is a saved game (`XCONTENTTYPE_SAVEDGAME`) of the signed-in profile, whose file name is the slot's name in capitals; `SDL_OpenUserStorage()` uses "DATA". The profile is the first one signed in; if none is, `XShowSigninUI()` is shown and waited for (`XN_SYS_UI` notifications).
- **Files:** while the storage is open, the saved game is mounted (`XContentCreate()`) as a drive, `sdlsave<n>:\`, and the storage's operations are fsops and `SDL_RWFromFile()` on it. `GENERIC_OpenFileStorage()` isn't used: it takes `sdlsave0:\` for a relative path. Closing is `XContentClose()`, which keeps the changes.
- **Creating:** a slot that doesn't exist opens empty, and the saved game is created at the first write (`XCONTENTFLAG_CREATEALWAYS`). The device is the one picked earlier in the session (per profile), or `XShowDeviceSelectorUI()` picks it, without showing anything when there's only one device. If the player cancels, writes to that storage fail without asking again. Existing saved games are found with `XContentCreateEnumerator()` on any device.
- **Damaged:** `ERROR_FILE_CORRUPT` opens empty; the first write deletes and recreates it.
- **Names:** the display name, set at creation only (the system can't change it later): `SDL_SetStorageSaveInfo()`'s subtitle, or its title, or "<app> - <slot>" ("<app>" for "DATA"). `SDL_HINT_STORAGE_ICON` is the thumbnail (`XContentSetThumbnail()`).
- **Flags:** none are supported (no system save and load screens), so `has_slot_dialogs` is false. `no_fallback` is true.
- **System screens:** they're only drawn when the game shows a frame, so the waits call `XBOX360_SystemUIFrame()`.
- **Space remaining:** the device's free space (`XContentGetDeviceData()`), or `SDL_MAX_UINT64` before a device is picked.
- Without a title ID, every XContent call fails with `ERROR_FUNCTION_FAILED` (1627); the error says so.

## Testing status (2026-12-19)

- **PS3 devkit:**
  - `teststorage` with no arguments: 0 failures;
  - with a player:
    - `dialogsave` with `SDL_STORAGE_ICON`: the list showed the hint's icon;
    - `dialogload`: after a load, the system's "Load completed." message waits for ○;
    - `confirmsave`, which showed the game's ICON0.PNG by default;
    - `confirmload`;
    - `nokey`, which found the fallback bug that `no_fallback` fixes;
    - `makebroken`, then `loadbroken`. Between the two, the slot's `SDLDATA.BIN` was overwritten with garbage of the same size over the custom firmware's FTP, since games can't open save data files even on a devkit. The system showed "The data is corrupted.", the slot opened empty, and saving replaced it.
- **Windows:**
  - `teststorage` against a MinGW CMake build: 0 failures;
  - the VS2022 `VisualC` project builds.
- **Builds:** PS3 static and shared (.sprx) and the Xbox 360 build cleanly.
- **Xbox 360 devkit (2026-12-20):** `teststorage`: 0 failures, with the device selector answered through xbdm's input automation (four devices, so it's always shown) and seen drawn over the game; cancelling it fails the writes with "No storage device was picked to save to"; the sign-in screen (forced, in a temporary build) is drawn and its end detected; a saved game overwritten with garbage over xbdm opened empty and was replaced.
