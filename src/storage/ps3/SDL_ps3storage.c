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

#if defined(SDL_STORAGE_PRIVATE) && defined(__PS3__)

/* User storage in the PS3's save data.

   Only the system's save data utility may read and write save data, a save
   at a time, through callbacks that name each file to read or write. File
   names are 8.3, capitals only, with no folders. So a slot (a save data
   directory, <title ID>-<slot>) holds the game's whole tree in one packed
   file, plus the system's PARAM.SFO and the icon. The tree is loaded into
   memory when the storage is opened, and packed and saved when it's
   closed, if anything changed.

   The utility runs on a thread of its own, as Sony requires, while the
   thread that opened or closed the storage waits. The system draws its
   dialogs and indicator into the frames shown meanwhile, so if that's the
   thread that shows the game's frames, it keeps showing the last one, as
   the message box does. */

#include "SDL_filesystem.h"
#include "SDL_hints.h"
#include "SDL_rwops.h"
#include "SDL_thread.h"
#include "SDL_timer.h"
#include "../SDL_sysstorage.h"
#include "../../filesystem/ps3/SDL_ps3filesystem.h"
#include "../../video/ps3/SDL_PS3video.h"

#include <time.h>
#include <sysutil/sysutil_common.h>
#include <sysutil/sysutil_savedata.h>

/* The packed tree: "SDLS", a version, the number of entries, then each
   entry's header, path and data, all big-endian */
#define PS3_PACK_MAGIC   0x53444C53 /* "SDLS" */
#define PS3_PACK_VERSION 1
#define PS3_PACK_FILE    "SDLDATA.BIN" /* the packed tree, unprotected */
#define PS3_PACK_SECURE  "SDLDATA.SEC" /* the packed tree, protected */

typedef struct PS3_PackHeader
{
    Uint32 magic;
    Uint32 version;
    Uint32 count;
} PS3_PackHeader;

typedef struct PS3_PackEntry
{
    Uint32 is_dir;
    Uint32 path_len;
    Uint64 size;
    Sint64 modify_time;
} PS3_PackEntry;

/* The slot name in a directory name follows the title ID and a hyphen */
#define PS3_TITLE_ID_LEN 9
#define PS3_NEW_SLOT_DIGITS 4
#define PS3_DEFAULT_PREFIX "SAVE"
/* The slot that SDL_OpenUserStorage() opens */
#define PS3_DEFAULT_SLOT "DATA"

#define PS3_FILE_LIST_MAX 32
#define PS3_SIZE_KB(size) ((int)(((Uint64)(size) + 1023) / 1024))
#define PS3_THREAD_STACK (64 * 1024)
/* Frames to keep showing once the utility is done, while its dialog closes */
#define PS3_CLOSING_FRAMES 30

typedef struct PS3_StorageEntry
{
    char *path; /* relative, no '/' at either end */
    Uint8 *data;
    Uint64 size;
    SDL_bool is_dir;
    SDL_Time modify_time;
} PS3_StorageEntry;

typedef struct PS3_Storage
{
    PS3_StorageEntry *entries;
    int num_entries;
    int max_entries;

    Uint32 flags;
    char dir_name[CELL_SAVEDATA_DIRNAME_SIZE];   /* empty until it's known */
    char prefix[CELL_SAVEDATA_DIRNAME_SIZE];     /* the saves the dialogs list */
    SDL_bool dirty;
    SDL_bool broken;                             /* recreate it when saving */

    char title[CELL_SAVEDATA_SYSP_TITLE_SIZE];
    char subtitle[CELL_SAVEDATA_SYSP_SUBTITLE_SIZE];
    char detail[CELL_SAVEDATA_SYSP_DETAIL_SIZE];

    /* What was there when it was loaded, for the space remaining */
    SDL_bool knows_free_space;
    Uint64 free_space;
    Uint64 loaded_size;
} PS3_Storage;

typedef enum PS3_SaveDataMode
{
    PS3_SAVEDATA_AUTO,
    PS3_SAVEDATA_FIXED,
    PS3_SAVEDATA_LIST
} PS3_SaveDataMode;

/* A run of the utility */
typedef struct PS3_SaveDataOp
{
    PS3_Storage *storage;
    SDL_bool saving;
    PS3_SaveDataMode mode;
    int step;
    int result;
    SDL_atomic_t done;
    char error[128];        /* set by the callbacks */
    SDL_bool cbresult_broken;

    char dir_name[CELL_SAVEDATA_DIRNAME_SIZE]; /* what was picked */
    char new_dir_name[CELL_SAVEDATA_DIRNAME_SIZE];
    SDL_bool new_data;

    /* Protection */
    SDL_bool secure;
    unsigned char secure_id[CELL_SAVEDATA_SECUREFILEID_SIZE];

    /* Saving */
    Uint8 *pack;
    Uint32 pack_size;
    void *icon;
    Uint32 icon_size;
    SDL_bool delete_other_pack;
    CellSaveDataSystemFileParam param;
    CellSaveDataAutoIndicator indicator;
    CellSaveDataListNewData new_data_entry;
    CellSaveDataNewDataIcon new_data_icon;

    /* Loading */
    Uint8 *loaded;
    Uint32 loaded_size;
    SDL_bool loaded_secure;
    SDL_bool has_pack;
} PS3_SaveDataOp;

static SDL_Time PS3_Now(void)
{
    return (SDL_Time)time(NULL) * 1000000000;
}

/* In-memory tree */

/* A copy of the path with no '/' at either end, and none repeated */
static char *PS3_NormalizePath(const char *path)
{
    char *result = (char *)SDL_malloc(SDL_strlen(path) + 1);
    char *out = result;

    if (!result) {
        SDL_OutOfMemory();
        return NULL;
    }
    while (*path) {
        if (*path == '/') {
            if (out != result && path[1] && path[1] != '/') {
                *out++ = '/';
            }
        } else {
            *out++ = *path;
        }
        ++path;
    }
    *out = '\0';
    return result;
}

static int PS3_FindEntry(PS3_Storage *storage, const char *path)
{
    int i;

    for (i = 0; i < storage->num_entries; ++i) {
        if (SDL_strcmp(storage->entries[i].path, path) == 0) {
            return i;
        }
    }
    return -1;
}

/* Takes the path, which must be normalized */
static PS3_StorageEntry *PS3_AddEntry(PS3_Storage *storage, char *path, SDL_bool is_dir)
{
    PS3_StorageEntry *entry;

    if (storage->num_entries == storage->max_entries) {
        const int max = storage->max_entries ? storage->max_entries * 2 : 16;
        PS3_StorageEntry *entries = (PS3_StorageEntry *)SDL_realloc(storage->entries, max * sizeof(*entries));
        if (!entries) {
            SDL_free(path);
            SDL_OutOfMemory();
            return NULL;
        }
        storage->entries = entries;
        storage->max_entries = max;
    }
    entry = &storage->entries[storage->num_entries++];
    SDL_zerop(entry);
    entry->path = path;
    entry->is_dir = is_dir;
    entry->modify_time = PS3_Now();
    return entry;
}

static void PS3_RemoveEntry(PS3_Storage *storage, int index)
{
    SDL_free(storage->entries[index].path);
    SDL_free(storage->entries[index].data);
    storage->entries[index] = storage->entries[--storage->num_entries];
}

static void PS3_FreeEntries(PS3_Storage *storage)
{
    while (storage->num_entries > 0) {
        PS3_RemoveEntry(storage, storage->num_entries - 1);
    }
    SDL_free(storage->entries);
    storage->entries = NULL;
    storage->max_entries = 0;
}

/* Whether the directory the normalized path is in exists; like a
   filesystem, writing a file doesn't create it */
static SDL_bool PS3_ParentExists(PS3_Storage *storage, const char *path)
{
    const char *slash = SDL_strrchr(path, '/');
    char *parent;
    int index;

    if (!slash) {
        return SDL_TRUE; /* the root */
    }
    parent = (char *)SDL_malloc(slash - path + 1);
    if (!parent) {
        SDL_OutOfMemory();
        return SDL_FALSE;
    }
    SDL_memcpy(parent, path, slash - path);
    parent[slash - path] = '\0';
    index = PS3_FindEntry(storage, parent);
    SDL_free(parent);
    if (index < 0 || !storage->entries[index].is_dir) {
        SDL_SetError("Parent directory doesn't exist");
        return SDL_FALSE;
    }
    return SDL_TRUE;
}

/* Makes the normalized directory and the ones it's in, like
   SDL_CreateDirectory() */
static SDL_bool PS3_MakeDirectories(PS3_Storage *storage, const char *path)
{
    char *dir = SDL_strdup(path);
    char *end;

    if (!dir) {
        SDL_OutOfMemory();
        return SDL_FALSE;
    }
    /* Each directory on the way, ending with the whole path */
    end = dir;
    for (;;) {
        char *slash = SDL_strchr(end, '/');
        int index;

        if (slash) {
            *slash = '\0';
        }
        index = PS3_FindEntry(storage, dir);
        if (index < 0) {
            char *copy = SDL_strdup(dir);
            if (!copy || !PS3_AddEntry(storage, copy, SDL_TRUE)) {
                SDL_free(dir);
                return SDL_FALSE;
            }
        } else if (!storage->entries[index].is_dir) {
            SDL_SetError("'%s' is a file", dir);
            SDL_free(dir);
            return SDL_FALSE;
        }
        if (!slash) {
            break;
        }
        *slash = '/';
        end = slash + 1;
    }
    SDL_free(dir);
    return SDL_TRUE;
}

static Uint64 PS3_PackedSize(PS3_Storage *storage)
{
    Uint64 size = sizeof(PS3_PackHeader);
    int i;

    for (i = 0; i < storage->num_entries; ++i) {
        size += sizeof(PS3_PackEntry) + SDL_strlen(storage->entries[i].path) + storage->entries[i].size;
    }
    return size;
}

static Uint8 *PS3_Pack(PS3_Storage *storage, Uint32 *size)
{
    const Uint64 total = PS3_PackedSize(storage);
    PS3_PackHeader header;
    Uint8 *pack, *ptr;
    int i;

    if (total > 0x7FFFFFFF) {
        SDL_SetError("The save data is too big");
        return NULL;
    }
    pack = (Uint8 *)SDL_malloc((size_t)total);
    if (!pack) {
        SDL_OutOfMemory();
        return NULL;
    }
    header.magic = SDL_SwapBE32(PS3_PACK_MAGIC);
    header.version = SDL_SwapBE32(PS3_PACK_VERSION);
    header.count = SDL_SwapBE32((Uint32)storage->num_entries);
    SDL_memcpy(pack, &header, sizeof(header));
    ptr = pack + sizeof(header);
    for (i = 0; i < storage->num_entries; ++i) {
        const PS3_StorageEntry *entry = &storage->entries[i];
        const size_t path_len = SDL_strlen(entry->path);
        PS3_PackEntry packed;

        packed.is_dir = SDL_SwapBE32(entry->is_dir ? 1 : 0);
        packed.path_len = SDL_SwapBE32((Uint32)path_len);
        packed.size = SDL_SwapBE64(entry->size);
        packed.modify_time = (Sint64)SDL_SwapBE64((Uint64)entry->modify_time);
        SDL_memcpy(ptr, &packed, sizeof(packed));
        ptr += sizeof(packed);
        SDL_memcpy(ptr, entry->path, path_len);
        ptr += path_len;
        if (entry->size) {
            SDL_memcpy(ptr, entry->data, (size_t)entry->size);
            ptr += entry->size;
        }
    }
    *size = (Uint32)total;
    return pack;
}

static SDL_bool PS3_Unpack(PS3_Storage *storage, const Uint8 *pack, Uint32 size)
{
    PS3_PackHeader header;
    const Uint8 *ptr = pack, *end = pack + size;
    Uint32 i, count;

    if (size < sizeof(header)) {
        return SDL_FALSE;
    }
    SDL_memcpy(&header, ptr, sizeof(header));
    ptr += sizeof(header);
    if (SDL_SwapBE32(header.magic) != PS3_PACK_MAGIC || SDL_SwapBE32(header.version) != PS3_PACK_VERSION) {
        return SDL_FALSE;
    }
    count = SDL_SwapBE32(header.count);
    for (i = 0; i < count; ++i) {
        PS3_PackEntry packed;
        PS3_StorageEntry *entry;
        Uint32 path_len;
        Uint64 entry_size;
        char *path;

        if ((size_t)(end - ptr) < sizeof(packed)) {
            return SDL_FALSE;
        }
        SDL_memcpy(&packed, ptr, sizeof(packed));
        ptr += sizeof(packed);
        path_len = SDL_SwapBE32(packed.path_len);
        entry_size = SDL_SwapBE64(packed.size);
        if (path_len == 0 || (Uint64)(end - ptr) < (Uint64)path_len + entry_size) {
            return SDL_FALSE;
        }
        path = (char *)SDL_malloc(path_len + 1);
        if (!path) {
            return SDL_FALSE;
        }
        SDL_memcpy(path, ptr, path_len);
        path[path_len] = '\0';
        ptr += path_len;
        entry = PS3_AddEntry(storage, path, packed.is_dir ? SDL_TRUE : SDL_FALSE);
        if (!entry) {
            return SDL_FALSE;
        }
        entry->modify_time = (SDL_Time)SDL_SwapBE64((Uint64)packed.modify_time);
        if (!entry->is_dir) {
            entry->size = entry_size;
            entry->data = (Uint8 *)SDL_malloc(entry_size ? (size_t)entry_size : 1);
            if (!entry->data) {
                return SDL_FALSE;
            }
            SDL_memcpy(entry->data, ptr, (size_t)entry_size);
            ptr += entry_size;
        }
    }
    return (ptr == end) ? SDL_TRUE : SDL_FALSE;
}

/* The save data utility */

static void PS3_SetOpError(PS3_SaveDataOp *op, const char *error)
{
    if (!op->error[0]) {
        SDL_strlcpy(op->error, error, sizeof(op->error));
    }
}

static SDL_bool PS3_DirListHas(CellSaveDataListGet *get, const char *dir_name)
{
    unsigned int i;

    for (i = 0; i < get->dirListNum; ++i) {
        if (SDL_strcmp(get->dirList[i].dirName, dir_name) == 0) {
            return SDL_TRUE;
        }
    }
    return SDL_FALSE;
}

/* The first <prefix><number> that isn't taken, for a new save */
static SDL_bool PS3_NewDirName(PS3_SaveDataOp *op, CellSaveDataListGet *get)
{
    int number;

    for (number = 1; number < 10000; ++number) {
        SDL_snprintf(op->new_dir_name, sizeof(op->new_dir_name), "%s%.4d", op->storage->prefix, number);
        if (!PS3_DirListHas(get, op->new_dir_name)) {
            return SDL_TRUE;
        }
    }
    return SDL_FALSE;
}

static void PS3_ListCallback(CellSaveDataCBResult *cbResult, CellSaveDataListGet *get, CellSaveDataListSet *set)
{
    PS3_SaveDataOp *op = (PS3_SaveDataOp *)cbResult->userdata;

    set->fixedList = get->dirList;
    set->fixedListNum = SDL_min(get->dirListNum, (unsigned int)CELL_SAVEDATA_LISTITEM_MAX);
    set->reserved = NULL;
    set->newData = NULL;
    if (op->storage->dir_name[0] && PS3_DirListHas(get, op->storage->dir_name)) {
        /* The save it was loaded from */
        set->focusPosition = CELL_SAVEDATA_FOCUSPOS_DIRNAME;
        set->focusDirName = op->storage->dir_name;
    } else {
        set->focusPosition = op->saving ? CELL_SAVEDATA_FOCUSPOS_NEWDATA : CELL_SAVEDATA_FOCUSPOS_LATEST;
        set->focusDirName = NULL;
    }
    if (op->saving) {
        if (get->dirListNum < CELL_SAVEDATA_LISTITEM_MAX && PS3_NewDirName(op, get)) {
            SDL_zero(op->new_data_icon);
            op->new_data_icon.title = NULL;
            op->new_data_icon.iconBuf = op->icon;
            op->new_data_icon.iconBufSize = op->icon_size;
            SDL_zero(op->new_data_entry);
            op->new_data_entry.iconPosition = CELL_SAVEDATA_ICONPOS_HEAD;
            op->new_data_entry.dirName = op->new_dir_name;
            op->new_data_entry.icon = &op->new_data_icon;
            set->newData = &op->new_data_entry;
        } else if (set->focusPosition == CELL_SAVEDATA_FOCUSPOS_NEWDATA) {
            set->focusPosition = CELL_SAVEDATA_FOCUSPOS_LATEST;
        }
    }
    cbResult->result = CELL_SAVEDATA_CBRESULT_OK_NEXT;
}

static void PS3_FixedCallback(CellSaveDataCBResult *cbResult, CellSaveDataListGet *get, CellSaveDataFixedSet *set)
{
    PS3_SaveDataOp *op = (PS3_SaveDataOp *)cbResult->userdata;

    SDL_strlcpy(op->dir_name, op->storage->dir_name, sizeof(op->dir_name));
    set->dirName = op->dir_name;
    set->newIcon = NULL;
    set->option = CELL_SAVEDATA_OPTION_NONE;
    if (!PS3_DirListHas(get, op->dir_name)) {
        if (op->saving) {
            /* The confirmation shows the new save's icon */
            SDL_zero(op->new_data_icon);
            op->new_data_icon.iconBuf = op->icon;
            op->new_data_icon.iconBufSize = op->icon_size;
            set->newIcon = &op->new_data_icon;
        } else {
            /* Nothing to load, so nothing to ask */
            set->option = CELL_SAVEDATA_OPTION_NOCONFIRM;
        }
    }
    cbResult->result = CELL_SAVEDATA_CBRESULT_OK_NEXT;
}

static const char *PS3_PackName(SDL_bool secure)
{
    return secure ? PS3_PACK_SECURE : PS3_PACK_FILE;
}

static void PS3_StatCallback(CellSaveDataCBResult *cbResult, CellSaveDataStatGet *get, CellSaveDataStatSet *set)
{
    PS3_SaveDataOp *op = (PS3_SaveDataOp *)cbResult->userdata;
    PS3_Storage *storage = op->storage;
    const CellSaveDataFileStat *existing = NULL, *other = NULL;
    unsigned int i;

    SDL_strlcpy(op->dir_name, get->dir.dirName, sizeof(op->dir_name));
    op->new_data = (get->isNewData == CELL_SAVEDATA_ISNEWDATA_YES) ? SDL_TRUE : SDL_FALSE;
    storage->knows_free_space = SDL_TRUE;
    storage->free_space = (get->hddFreeSizeKB > 0) ? (Uint64)get->hddFreeSizeKB * 1024 : 0;
    set->setParam = NULL;
    set->indicator = NULL;
    op->step = 0;

    if (!op->new_data) {
        if (get->fileListNum < get->fileNum) {
            /* Not ours */
            cbResult->result = CELL_SAVEDATA_CBRESULT_ERR_BROKEN;
            return;
        }
        for (i = 0; i < get->fileListNum; ++i) {
            const CellSaveDataFileStat *file = &get->fileList[i];
            if (SDL_strcmp(file->fileName, PS3_PackName(op->secure)) == 0) {
                existing = file;
            } else if (SDL_strcmp(file->fileName, PS3_PackName(!op->secure)) == 0) {
                other = file;
            }
        }
    }

    if (!op->saving) {
        if (op->new_data) {
            /* Nothing to load: the storage starts empty */
            cbResult->result = CELL_SAVEDATA_CBRESULT_OK_LAST;
            return;
        }
        /* The text shown with it is kept for when it's saved again */
        SDL_strlcpy(storage->title, get->getParam.title, sizeof(storage->title));
        SDL_strlcpy(storage->subtitle, get->getParam.subTitle, sizeof(storage->subtitle));
        SDL_strlcpy(storage->detail, get->getParam.detail, sizeof(storage->detail));
        if (!existing && other) {
            if (!op->secure) {
                PS3_SetOpError(op, "The save data is protected; set SDL_HINT_PS3_SAVEDATA_SECUREFILEID");
                cbResult->result = CELL_SAVEDATA_CBRESULT_ERR_FAILURE;
                return;
            }
            /* Saved before it was protected */
            existing = other;
            op->loaded_secure = SDL_FALSE;
        } else {
            op->loaded_secure = op->secure;
        }
        if (!existing) {
            /* Another program's save data, or an empty one */
            cbResult->result = CELL_SAVEDATA_CBRESULT_OK_LAST;
            return;
        }
        if (existing->st_size > 0x7FFFFFFF) {
            cbResult->result = CELL_SAVEDATA_CBRESULT_ERR_BROKEN;
            return;
        }
        op->loaded_size = (Uint32)existing->st_size;
        op->loaded = (Uint8 *)SDL_malloc(op->loaded_size ? op->loaded_size : 1);
        if (!op->loaded) {
            PS3_SetOpError(op, "Out of memory");
            cbResult->result = CELL_SAVEDATA_CBRESULT_ERR_FAILURE;
            return;
        }
        op->has_pack = SDL_TRUE;
        set->reCreateMode = CELL_SAVEDATA_RECREATE_NO_NOBROKEN;
        cbResult->result = CELL_SAVEDATA_CBRESULT_OK_NEXT;
        return;
    }

    /* Saving: is there room? */
    {
        int need_kb;

        if (op->new_data) {
            need_kb = PS3_SIZE_KB(op->pack_size) + PS3_SIZE_KB(op->icon_size) + get->sysSizeKB;
        } else {
            need_kb = PS3_SIZE_KB(op->pack_size) + PS3_SIZE_KB(op->icon_size);
            if (existing) {
                need_kb -= PS3_SIZE_KB(existing->st_size);
            }
            for (i = 0; i < get->fileListNum; ++i) {
                if (get->fileList[i].fileType == CELL_SAVEDATA_FILETYPE_CONTENT_ICON0) {
                    need_kb -= PS3_SIZE_KB(get->fileList[i].st_size);
                }
            }
        }
        if (need_kb > get->hddFreeSizeKB) {
            cbResult->errNeedSizeKB = get->hddFreeSizeKB - need_kb;
            cbResult->result = CELL_SAVEDATA_CBRESULT_ERR_NOSPACE;
            return;
        }
    }

    SDL_zero(op->param);
    SDL_strlcpy(op->param.title, storage->title, sizeof(op->param.title));
    SDL_strlcpy(op->param.subTitle, storage->subtitle, sizeof(op->param.subTitle));
    SDL_strlcpy(op->param.detail, storage->detail, sizeof(op->param.detail));
    op->param.attribute = CELL_SAVEDATA_ATTR_NORMAL;
    set->setParam = &op->param;
    set->reCreateMode = storage->broken ? CELL_SAVEDATA_RECREATE_YES : CELL_SAVEDATA_RECREATE_NO;
    if (op->mode == PS3_SAVEDATA_AUTO && SDL_GetHintBoolean(SDL_HINT_PS3_SAVEDATA_INDICATOR, SDL_TRUE)) {
        /* The system's own picture and message */
        SDL_zero(op->indicator);
        op->indicator.dispPosition = CELL_SAVEDATA_INDICATORPOS_LOWER_RIGHT | CELL_SAVEDATA_INDICATORPOS_MSGALIGN_RIGHT;
        op->indicator.dispMode = CELL_SAVEDATA_INDICATORMODE_BLINK;
        set->indicator = &op->indicator;
    }
    /* The other kind of pack would be loaded instead of this one */
    op->delete_other_pack = (other != NULL) ? SDL_TRUE : SDL_FALSE;
    cbResult->result = CELL_SAVEDATA_CBRESULT_OK_NEXT;
}

static void PS3_SetPackFile(PS3_SaveDataOp *op, CellSaveDataFileSet *set, SDL_bool secure)
{
    set->fileName = (char *)PS3_PackName(secure);
    if (secure) {
        set->fileType = CELL_SAVEDATA_FILETYPE_SECUREFILE;
        SDL_memcpy(set->secureFileId, op->secure_id, sizeof(set->secureFileId));
    } else {
        set->fileType = CELL_SAVEDATA_FILETYPE_NORMALFILE;
    }
}

static void PS3_FileCallback(CellSaveDataCBResult *cbResult, CellSaveDataFileGet *get, CellSaveDataFileSet *set)
{
    PS3_SaveDataOp *op = (PS3_SaveDataOp *)cbResult->userdata;

    set->reserved = NULL;
    set->fileOffset = 0;
    cbResult->result = CELL_SAVEDATA_CBRESULT_OK_NEXT;

    if (!op->saving) {
        /* Read the pack, then unpack it */
        if (op->step++ == 0) {
            set->fileOperation = CELL_SAVEDATA_FILEOP_READ;
            PS3_SetPackFile(op, set, op->loaded_secure);
            set->fileSize = op->loaded_size;
            set->fileBufSize = op->loaded_size;
            set->fileBuf = op->loaded;
        } else if (get->excSize != op->loaded_size || !PS3_Unpack(op->storage, op->loaded, op->loaded_size)) {
            cbResult->result = CELL_SAVEDATA_CBRESULT_ERR_BROKEN;
        } else {
            cbResult->result = CELL_SAVEDATA_CBRESULT_OK_LAST;
        }
        return;
    }

    /* Saving: delete the other kind of pack, write the icon, then the pack */
    for (;;) {
        switch (op->step++) {
        case 0:
            if (op->delete_other_pack) {
                set->fileOperation = CELL_SAVEDATA_FILEOP_DELETE;
                PS3_SetPackFile(op, set, !op->secure);
                set->fileSize = 0;
                set->fileBufSize = 0;
                set->fileBuf = NULL;
                return;
            }
            break;
        case 1:
            if (op->icon) {
                set->fileOperation = CELL_SAVEDATA_FILEOP_WRITE;
                set->fileType = CELL_SAVEDATA_FILETYPE_CONTENT_ICON0;
                set->fileName = NULL;
                set->fileSize = op->icon_size;
                set->fileBufSize = op->icon_size;
                set->fileBuf = op->icon;
                return;
            }
            break;
        case 2:
            set->fileOperation = CELL_SAVEDATA_FILEOP_WRITE;
            PS3_SetPackFile(op, set, op->secure);
            set->fileSize = op->pack_size;
            set->fileBufSize = op->pack_size;
            set->fileBuf = op->pack;
            return;
        default:
            cbResult->result = CELL_SAVEDATA_CBRESULT_OK_LAST;
            return;
        }
    }
}

static int SDLCALL PS3_SaveDataThread(void *data)
{
    PS3_SaveDataOp *op = (PS3_SaveDataOp *)data;
    PS3_Storage *storage = op->storage;
    CellSaveDataSetBuf buf;
    CellSaveDataSetList list;
    int result;

    SDL_zero(buf);
    if (op->mode != PS3_SAVEDATA_AUTO) {
        buf.dirListMax = CELL_SAVEDATA_DIRLIST_MAX;
    }
    buf.fileListMax = PS3_FILE_LIST_MAX;
    buf.bufSize = SDL_max(buf.dirListMax * sizeof(CellSaveDataDirList), buf.fileListMax * sizeof(CellSaveDataFileStat));
    buf.buf = SDL_malloc(buf.bufSize);
    if (!buf.buf) {
        PS3_SetOpError(op, "Out of memory");
        op->result = CELL_SAVEDATA_ERROR_INTERNAL;
        SDL_AtomicSet(&op->done, 1);
        return 0;
    }

    SDL_zero(list);
    list.sortType = CELL_SAVEDATA_SORTTYPE_MODIFIEDTIME;
    list.sortOrder = CELL_SAVEDATA_SORTORDER_DESCENT;
    list.dirNamePrefix = (op->mode == PS3_SAVEDATA_LIST) ? storage->prefix : storage->dir_name;

    switch (op->mode) {
    case PS3_SAVEDATA_AUTO:
        result = op->saving ?
            cellSaveDataAutoSave2(CELL_SAVEDATA_VERSION_420, storage->dir_name, CELL_SAVEDATA_ERRDIALOG_ALWAYS, &buf,
                                  PS3_StatCallback, PS3_FileCallback, SYS_MEMORY_CONTAINER_ID_INVALID, op) :
            cellSaveDataAutoLoad2(CELL_SAVEDATA_VERSION_420, storage->dir_name, CELL_SAVEDATA_ERRDIALOG_ALWAYS, &buf,
                                  PS3_StatCallback, PS3_FileCallback, SYS_MEMORY_CONTAINER_ID_INVALID, op);
        break;
    case PS3_SAVEDATA_FIXED:
        result = op->saving ?
            cellSaveDataFixedSave2(CELL_SAVEDATA_VERSION_420, &list, &buf, PS3_FixedCallback,
                                   PS3_StatCallback, PS3_FileCallback, SYS_MEMORY_CONTAINER_ID_INVALID, op) :
            cellSaveDataFixedLoad2(CELL_SAVEDATA_VERSION_420, &list, &buf, PS3_FixedCallback,
                                   PS3_StatCallback, PS3_FileCallback, SYS_MEMORY_CONTAINER_ID_INVALID, op);
        break;
    default:
        result = op->saving ?
            cellSaveDataListSave2(CELL_SAVEDATA_VERSION_420, &list, &buf, PS3_ListCallback,
                                  PS3_StatCallback, PS3_FileCallback, SYS_MEMORY_CONTAINER_ID_INVALID, op) :
            cellSaveDataListLoad2(CELL_SAVEDATA_VERSION_420, &list, &buf, PS3_ListCallback,
                                  PS3_StatCallback, PS3_FileCallback, SYS_MEMORY_CONTAINER_ID_INVALID, op);
        break;
    }
    SDL_free(buf.buf);
    op->result = result;
    SDL_AtomicSet(&op->done, 1);
    return 0;
}

/* Runs the utility, showing frames meanwhile if this thread shows them */
static void PS3_RunSaveData(PS3_SaveDataOp *op)
{
    PS3_DialogFrames frames;
    SDL_bool show_frames = PS3_IsDisplayThread();
    SDL_Thread *thread;
    int i;

    if (show_frames && PS3_BeginDialogFrames(&frames) < 0) {
        show_frames = SDL_FALSE;
    }
    thread = SDL_CreateThreadWithStackSize(PS3_SaveDataThread, "SDLSaveData", PS3_THREAD_STACK, op);
    if (!thread) {
        if (show_frames) {
            PS3_EndDialogFrames(&frames);
        }
        PS3_SetOpError(op, SDL_GetError());
        op->result = CELL_SAVEDATA_ERROR_INTERNAL;
        return;
    }
    while (!SDL_AtomicGet(&op->done)) {
        if (show_frames) {
            cellSysutilCheckCallback();
            PS3_PresentDialogFrame(&frames);
        } else {
            /* The thread that shows frames handles system events too */
            SDL_Delay(10);
        }
    }
    SDL_WaitThread(thread, NULL);
    if (show_frames) {
        if (op->mode != PS3_SAVEDATA_AUTO) {
            for (i = 0; i < PS3_CLOSING_FRAMES; ++i) {
                cellSysutilCheckCallback();
                PS3_PresentDialogFrame(&frames);
            }
        }
        PS3_EndDialogFrames(&frames);
    }
}

static void PS3_SetSaveDataError(PS3_SaveDataOp *op)
{
    if (op->error[0]) {
        SDL_SetError("%s", op->error);
        return;
    }
    switch (op->result) {
    case CELL_SAVEDATA_RET_CANCEL:
        SDL_SetError("Cancelled");
        break;
    case CELL_SAVEDATA_ERROR_NOSPACE:
        SDL_SetError("There isn't enough space for the save data");
        break;
    case CELL_SAVEDATA_ERROR_BROKEN:
        SDL_SetError("The save data is damaged");
        break;
    case CELL_SAVEDATA_ERROR_ACCESS_ERROR:
        SDL_SetError("Couldn't access the hard disk");
        break;
    case CELL_SAVEDATA_ERROR_BUSY:
        SDL_SetError("The save data utility is busy");
        break;
    case CELL_SAVEDATA_ERROR_CBRESULT:
        SDL_SetError("The save data couldn't be used");
        break;
    default:
        SDL_SetError("The save data utility failed: 0x%.8x", (unsigned int)op->result);
        break;
    }
}

/* Reads the hint's key; it's not protected if there's none */
static SDL_bool PS3_GetSecureFileId(PS3_SaveDataOp *op)
{
    const char *hint = SDL_GetHint(SDL_HINT_PS3_SAVEDATA_SECUREFILEID);
    int i;

    op->secure = SDL_FALSE;
    if (!hint || !*hint) {
        return SDL_TRUE;
    }
    if (SDL_strlen(hint) != CELL_SAVEDATA_SECUREFILEID_SIZE * 2) {
        SDL_SetError("SDL_HINT_PS3_SAVEDATA_SECUREFILEID must be %d hexadecimal digits", CELL_SAVEDATA_SECUREFILEID_SIZE * 2);
        return SDL_FALSE;
    }
    for (i = 0; i < CELL_SAVEDATA_SECUREFILEID_SIZE * 2; ++i) {
        const char c = hint[i];
        int value;

        if (c >= '0' && c <= '9') {
            value = c - '0';
        } else if (c >= 'a' && c <= 'f') {
            value = c - 'a' + 10;
        } else if (c >= 'A' && c <= 'F') {
            value = c - 'A' + 10;
        } else {
            SDL_SetError("SDL_HINT_PS3_SAVEDATA_SECUREFILEID must be %d hexadecimal digits", CELL_SAVEDATA_SECUREFILEID_SIZE * 2);
            return SDL_FALSE;
        }
        if (i & 1) {
            op->secure_id[i / 2] |= (unsigned char)value;
        } else {
            op->secure_id[i / 2] = (unsigned char)(value << 4);
        }
    }
    op->secure = SDL_TRUE;
    return SDL_TRUE;
}

/* The hint's icon, or the game's, or none */
static void PS3_LoadIcon(PS3_SaveDataOp *op)
{
    const char *hint = SDL_GetHint(SDL_HINT_STORAGE_ICON);
    const char *title_id, *title, *content_path;
    char *path = NULL;
    SDL_RWops *rw;
    Sint64 size;

    if (hint && *hint) {
        if (*hint == '/') {
            path = SDL_strdup(hint);
        } else {
            char *base = SDL_GetBasePath();
            if (base) {
                SDL_asprintf(&path, "%s%s", base, hint);
                SDL_free(base);
            }
        }
    } else {
        PS3_GetBootInfo(&title_id, &title, &content_path);
        if (*content_path) {
            SDL_asprintf(&path, "%s/ICON0.PNG", content_path);
        }
    }
    if (!path) {
        return;
    }
    rw = SDL_RWFromFile(path, "rb");
    SDL_free(path);
    if (!rw) {
        return;
    }
    size = SDL_RWsize(rw);
    if (size > 0 && size < 0x1000000) {
        op->icon = SDL_malloc((size_t)size);
        if (op->icon && SDL_RWread(rw, op->icon, (size_t)size, 1) == 1) {
            op->icon_size = (Uint32)size;
        } else {
            SDL_free(op->icon);
            op->icon = NULL;
        }
    }
    SDL_RWclose(rw);
}

static PS3_SaveDataMode PS3_ModeFor(PS3_Storage *storage, SDL_bool saving)
{
    if (storage->flags & (saving ? SDL_STORAGE_SLOT_DIALOG_SAVE : SDL_STORAGE_SLOT_DIALOG_LOAD)) {
        return PS3_SAVEDATA_LIST;
    }
    if (storage->flags & (saving ? SDL_STORAGE_SLOT_CONFIRM_SAVE : SDL_STORAGE_SLOT_CONFIRM_LOAD)) {
        return PS3_SAVEDATA_FIXED;
    }
    return PS3_SAVEDATA_AUTO;
}

static SDL_bool PS3_Load(PS3_Storage *storage)
{
    PS3_SaveDataOp op;

    SDL_zero(op);
    op.storage = storage;
    op.saving = SDL_FALSE;
    op.mode = PS3_ModeFor(storage, SDL_FALSE);
    if (!PS3_GetSecureFileId(&op)) {
        return SDL_FALSE;
    }
    PS3_RunSaveData(&op);
    SDL_free(op.loaded);

    if (op.result == CELL_SAVEDATA_RET_OK) {
        SDL_strlcpy(storage->dir_name, op.dir_name, sizeof(storage->dir_name));
        storage->loaded_size = op.has_pack ? op.loaded_size : 0;
        return SDL_TRUE;
    }
    PS3_FreeEntries(storage);
    storage->num_entries = 0;
    if (op.mode != PS3_SAVEDATA_LIST && !op.error[0] &&
        (op.result == CELL_SAVEDATA_ERROR_BROKEN || op.result == CELL_SAVEDATA_ERROR_CBRESULT)) {
        /* The system has told the player it's damaged; it starts again
           empty, and is recreated when it's saved */
        storage->broken = SDL_TRUE;
        return SDL_TRUE;
    }
    PS3_SetSaveDataError(&op);
    return SDL_FALSE;
}

static SDL_bool PS3_Save(PS3_Storage *storage)
{
    PS3_SaveDataOp op;
    SDL_bool result;

    SDL_zero(op);
    op.storage = storage;
    op.saving = SDL_TRUE;
    op.mode = PS3_ModeFor(storage, SDL_TRUE);
    if (!PS3_GetSecureFileId(&op)) {
        return SDL_FALSE;
    }
    op.pack = PS3_Pack(storage, &op.pack_size);
    if (!op.pack) {
        return SDL_FALSE;
    }
    PS3_LoadIcon(&op);
    PS3_RunSaveData(&op);
    SDL_free(op.pack);
    SDL_free(op.icon);

    if (op.result == CELL_SAVEDATA_RET_OK) {
        SDL_strlcpy(storage->dir_name, op.dir_name, sizeof(storage->dir_name));
        storage->broken = SDL_FALSE;
        storage->dirty = SDL_FALSE;
        result = SDL_TRUE;
    } else {
        PS3_SetSaveDataError(&op);
        result = SDL_FALSE;
    }
    return result;
}

/* SDL_StorageInterface */

static SDL_bool SDLCALL PS3_CloseStorage(void *userdata)
{
    PS3_Storage *storage = (PS3_Storage *)userdata;
    SDL_bool result = SDL_TRUE;

    if (storage->dirty) {
        result = PS3_Save(storage);
    }
    PS3_FreeEntries(storage);
    SDL_free(storage);
    return result;
}

static SDL_bool SDLCALL PS3_EnumerateStorageDirectory(void *userdata, const char *path, SDL_EnumerateDirectoryCallback callback, void *callback_userdata)
{
    PS3_Storage *storage = (PS3_Storage *)userdata;
    char *dir = PS3_NormalizePath(path);
    char *dirname = NULL;
    char **names;
    int num_names = 0;
    size_t dir_len;
    SDL_EnumerationResult result = SDL_ENUM_CONTINUE;
    int i;

    if (!dir) {
        return SDL_FALSE;
    }
    if (*dir) {
        i = PS3_FindEntry(storage, dir);
        if (i < 0 || !storage->entries[i].is_dir) {
            SDL_SetError("Can't open directory: %s", path);
            SDL_free(dir);
            return SDL_FALSE;
        }
    }
    /* The directory, with a '/' at the end unless it's the root */
    if (SDL_asprintf(&dirname, "%s%s", dir, *dir ? "/" : "") < 0) {
        SDL_free(dir);
        return SDL_FALSE;
    }
    /* The names, copied first, as the callback may change the tree */
    dir_len = SDL_strlen(dirname);
    names = (char **)SDL_malloc((storage->num_entries + 1) * sizeof(*names));
    if (!names) {
        SDL_free(dirname);
        SDL_free(dir);
        SDL_OutOfMemory();
        return SDL_FALSE;
    }
    for (i = 0; i < storage->num_entries; ++i) {
        const char *entry_path = storage->entries[i].path;
        if (SDL_strncmp(entry_path, dirname, dir_len) == 0 && !SDL_strchr(entry_path + dir_len, '/')) {
            names[num_names] = SDL_strdup(entry_path + dir_len);
            if (!names[num_names]) {
                result = SDL_ENUM_FAILURE;
                SDL_OutOfMemory();
                break;
            }
            ++num_names;
        }
    }
    for (i = 0; result == SDL_ENUM_CONTINUE && i < num_names; ++i) {
        result = callback(callback_userdata, dirname, names[i]);
    }
    for (i = 0; i < num_names; ++i) {
        SDL_free(names[i]);
    }
    SDL_free(names);
    SDL_free(dirname);
    SDL_free(dir);
    return (result != SDL_ENUM_FAILURE) ? SDL_TRUE : SDL_FALSE;
}

static SDL_bool SDLCALL PS3_GetStoragePathInfo(void *userdata, const char *path, SDL_PathInfo *info)
{
    PS3_Storage *storage = (PS3_Storage *)userdata;
    char *normalized = PS3_NormalizePath(path);
    int i;

    if (!normalized) {
        return SDL_FALSE;
    }
    if (!*normalized) {
        info->type = SDL_PATHTYPE_DIRECTORY;
        SDL_free(normalized);
        return SDL_TRUE;
    }
    i = PS3_FindEntry(storage, normalized);
    SDL_free(normalized);
    if (i < 0) {
        SDL_SetError("Can't stat: %s", path);
        return SDL_FALSE;
    }
    info->type = storage->entries[i].is_dir ? SDL_PATHTYPE_DIRECTORY : SDL_PATHTYPE_FILE;
    info->size = storage->entries[i].size;
    info->create_time = storage->entries[i].modify_time;
    info->modify_time = storage->entries[i].modify_time;
    info->access_time = storage->entries[i].modify_time;
    return SDL_TRUE;
}

static SDL_bool SDLCALL PS3_ReadStorageFile(void *userdata, const char *path, void *destination, Uint64 length)
{
    PS3_Storage *storage = (PS3_Storage *)userdata;
    char *normalized = PS3_NormalizePath(path);
    int i;

    if (!normalized) {
        return SDL_FALSE;
    }
    i = PS3_FindEntry(storage, normalized);
    SDL_free(normalized);
    if (i < 0 || storage->entries[i].is_dir) {
        SDL_SetError("Couldn't open %s", path);
        return SDL_FALSE;
    }
    if (length != storage->entries[i].size) {
        SDL_SetError("File length did not exactly match the destination length");
        return SDL_FALSE;
    }
    if (length) {
        SDL_memcpy(destination, storage->entries[i].data, (size_t)length);
    }
    return SDL_TRUE;
}

static SDL_bool SDLCALL PS3_WriteStorageFile(void *userdata, const char *path, const void *source, Uint64 length)
{
    PS3_Storage *storage = (PS3_Storage *)userdata;
    char *normalized;
    PS3_StorageEntry *entry;
    Uint8 *data;
    int i;

    if (length > 0x7FFFFFFF) {
        SDL_SetError("Write size is too big");
        return SDL_FALSE;
    }
    normalized = PS3_NormalizePath(path);
    if (!normalized) {
        return SDL_FALSE;
    }
    if (!*normalized) {
        SDL_SetError("Can't write to the root");
        SDL_free(normalized);
        return SDL_FALSE;
    }
    data = (Uint8 *)SDL_malloc(length ? (size_t)length : 1);
    if (!data) {
        SDL_free(normalized);
        SDL_OutOfMemory();
        return SDL_FALSE;
    }
    if (length) {
        SDL_memcpy(data, source, (size_t)length);
    }
    i = PS3_FindEntry(storage, normalized);
    if (i >= 0) {
        entry = &storage->entries[i];
        SDL_free(normalized);
        if (entry->is_dir) {
            SDL_SetError("'%s' is a directory", path);
            SDL_free(data);
            return SDL_FALSE;
        }
        SDL_free(entry->data);
        entry->modify_time = PS3_Now();
    } else {
        if (!PS3_ParentExists(storage, normalized)) {
            SDL_SetError("Couldn't open %s", path);
            SDL_free(normalized);
            SDL_free(data);
            return SDL_FALSE;
        }
        entry = PS3_AddEntry(storage, normalized, SDL_FALSE);
        if (!entry) {
            SDL_free(data);
            return SDL_FALSE;
        }
    }
    entry->data = data;
    entry->size = length;
    storage->dirty = SDL_TRUE;
    return SDL_TRUE;
}

static SDL_bool SDLCALL PS3_CreateStorageDirectory(void *userdata, const char *path)
{
    PS3_Storage *storage = (PS3_Storage *)userdata;
    char *normalized = PS3_NormalizePath(path);
    SDL_bool result;
    int i;

    if (!normalized) {
        return SDL_FALSE;
    }
    if (!*normalized) {
        SDL_free(normalized);
        return SDL_TRUE;
    }
    i = PS3_FindEntry(storage, normalized);
    if (i >= 0) {
        SDL_free(normalized);
        if (!storage->entries[i].is_dir) {
            SDL_SetError("Can't create directory: '%s' is a file", path);
            return SDL_FALSE;
        }
        return SDL_TRUE;
    }
    result = PS3_MakeDirectories(storage, normalized);
    SDL_free(normalized);
    storage->dirty = SDL_TRUE;
    return result;
}

static SDL_bool SDLCALL PS3_RemoveStoragePath(void *userdata, const char *path)
{
    PS3_Storage *storage = (PS3_Storage *)userdata;
    char *normalized = PS3_NormalizePath(path);
    size_t len;
    int i, j;

    if (!normalized) {
        return SDL_FALSE;
    }
    i = PS3_FindEntry(storage, normalized);
    if (i < 0) {
        /* It's already gone, this is a success */
        SDL_free(normalized);
        return SDL_TRUE;
    }
    if (storage->entries[i].is_dir) {
        len = SDL_strlen(normalized);
        for (j = 0; j < storage->num_entries; ++j) {
            const char *entry_path = storage->entries[j].path;
            if (SDL_strncmp(entry_path, normalized, len) == 0 && entry_path[len] == '/') {
                SDL_SetError("Can't remove path: directory not empty");
                SDL_free(normalized);
                return SDL_FALSE;
            }
        }
    }
    SDL_free(normalized);
    PS3_RemoveEntry(storage, i);
    storage->dirty = SDL_TRUE;
    return SDL_TRUE;
}

static SDL_bool SDLCALL PS3_RenameStoragePath(void *userdata, const char *oldpath, const char *newpath)
{
    PS3_Storage *storage = (PS3_Storage *)userdata;
    char *from = PS3_NormalizePath(oldpath);
    char *to = PS3_NormalizePath(newpath);
    SDL_bool result = SDL_FALSE;
    size_t from_len;
    int i, j;

    if (!from || !to) {
        goto done;
    }
    i = PS3_FindEntry(storage, from);
    if (i < 0 || !*to) {
        SDL_SetError("Can't rename path: %s", oldpath);
        goto done;
    }
    if (SDL_strcmp(from, to) == 0) {
        result = SDL_TRUE;
        goto done;
    }
    from_len = SDL_strlen(from);
    if (storage->entries[i].is_dir && SDL_strncmp(to, from, from_len) == 0 && to[from_len] == '/') {
        SDL_SetError("Can't move a directory into itself");
        goto done;
    }
    j = PS3_FindEntry(storage, to);
    if (j >= 0) {
        /* A file replaces a file */
        if (storage->entries[j].is_dir || storage->entries[i].is_dir) {
            SDL_SetError("Can't rename path: %s exists", newpath);
            goto done;
        }
        PS3_RemoveEntry(storage, j);
        i = PS3_FindEntry(storage, from);
    }
    if (!PS3_ParentExists(storage, to)) {
        SDL_SetError("Couldn't rename path: %s", newpath);
        goto done;
    }
    /* The entry, and everything in it if it's a directory */
    for (j = 0; j < storage->num_entries; ++j) {
        const char *entry_path = storage->entries[j].path;
        if (SDL_strncmp(entry_path, from, from_len) == 0 && (entry_path[from_len] == '\0' || entry_path[from_len] == '/')) {
            char *renamed = NULL;
            if (SDL_asprintf(&renamed, "%s%s", to, entry_path + from_len) < 0) {
                goto done;
            }
            SDL_free(storage->entries[j].path);
            storage->entries[j].path = renamed;
        }
    }
    storage->dirty = SDL_TRUE;
    result = SDL_TRUE;

done:
    SDL_free(from);
    SDL_free(to);
    return result;
}

static SDL_bool SDLCALL PS3_CopyStorageFile(void *userdata, const char *oldpath, const char *newpath)
{
    PS3_Storage *storage = (PS3_Storage *)userdata;
    char *from = PS3_NormalizePath(oldpath);
    SDL_bool result = SDL_FALSE;
    int i;

    if (!from) {
        return SDL_FALSE;
    }
    i = PS3_FindEntry(storage, from);
    SDL_free(from);
    if (i < 0 || storage->entries[i].is_dir) {
        SDL_SetError("Couldn't copy path: %s", oldpath);
        return SDL_FALSE;
    }
    /* Writing may move the entries */
    {
        const Uint64 size = storage->entries[i].size;
        Uint8 *copy = (Uint8 *)SDL_malloc(size ? (size_t)size : 1);
        if (!copy) {
            SDL_OutOfMemory();
            return SDL_FALSE;
        }
        SDL_memcpy(copy, storage->entries[i].data, (size_t)size);
        result = PS3_WriteStorageFile(storage, newpath, copy, size);
        SDL_free(copy);
    }
    return result;
}

static Uint64 SDLCALL PS3_GetStorageSpaceRemaining(void *userdata)
{
    PS3_Storage *storage = (PS3_Storage *)userdata;
    const Uint64 size = PS3_PackedSize(storage);

    if (!storage->knows_free_space) {
        return SDL_MAX_UINT64;
    }
    if (size > storage->free_space + storage->loaded_size) {
        return 0;
    }
    return storage->free_space + storage->loaded_size - size;
}

static const SDL_StorageInterface PS3_user_iface = {
    sizeof(SDL_StorageInterface),
    PS3_CloseStorage,
    NULL, /* ready */
    PS3_EnumerateStorageDirectory,
    PS3_GetStoragePathInfo,
    PS3_ReadStorageFile,
    PS3_WriteStorageFile,
    PS3_CreateStorageDirectory,
    PS3_RemoveStoragePath,
    PS3_RenameStoragePath,
    PS3_CopyStorageFile,
    PS3_GetStorageSpaceRemaining
};

static const char *PS3_GetSlot(void *userdata)
{
    PS3_Storage *storage = (PS3_Storage *)userdata;

    if (!storage->dir_name[0]) {
        return NULL;
    }
    return storage->dir_name + PS3_TITLE_ID_LEN + 1;
}

static SDL_bool PS3_SetSaveInfo(void *userdata, const char *title, const char *subtitle, const char *detail)
{
    PS3_Storage *storage = (PS3_Storage *)userdata;
    const char *title_id, *game_title, *content_path;

    if (!title) {
        PS3_GetBootInfo(&title_id, &game_title, &content_path);
        title = *game_title ? game_title : storage->title;
    }
    SDL_utf8strlcpy(storage->title, title, sizeof(storage->title));
    SDL_utf8strlcpy(storage->subtitle, subtitle ? subtitle : "", sizeof(storage->subtitle));
    SDL_utf8strlcpy(storage->detail, detail ? detail : "", sizeof(storage->detail));
    /* Saved even if nothing else changed */
    storage->dirty = SDL_TRUE;
    return SDL_TRUE;
}

static const SDL_StorageSlotInterface PS3_slot_iface = {
    PS3_GetSlot,
    PS3_SetSaveInfo
};

/* <title ID>-<slot>, in capitals */
static void PS3_MakeDirName(char *dir_name, size_t size, const char *title_id, const char *slot)
{
    char *ptr;

    SDL_snprintf(dir_name, size, "%.9s-%s", title_id, slot);
    for (ptr = dir_name; *ptr; ++ptr) {
        if (*ptr >= 'a' && *ptr <= 'z') {
            *ptr -= 'a' - 'A';
        }
    }
}

static SDL_Storage *PS3_User_CreateSlot(const char *org, const char *app, const char *slot, Uint32 flags)
{
    PS3_Storage *storage;
    SDL_Storage *result;
    const char *title_id, *title, *content_path;

    storage = (PS3_Storage *)SDL_calloc(1, sizeof(*storage));
    if (!storage) {
        SDL_OutOfMemory();
        return NULL;
    }
    storage->flags = flags;
    PS3_GetBootInfo(&title_id, &title, &content_path);
    if (flags & (SDL_STORAGE_SLOT_DIALOG_LOAD | SDL_STORAGE_SLOT_DIALOG_SAVE)) {
        PS3_MakeDirName(storage->prefix, sizeof(storage->prefix), title_id, slot ? slot : PS3_DEFAULT_PREFIX);
    } else {
        PS3_MakeDirName(storage->dir_name, sizeof(storage->dir_name), title_id, slot);
    }
    /* The XMB shows the game's title, or the application's name */
    SDL_utf8strlcpy(storage->title, *title ? title : (app ? app : ""), sizeof(storage->title));

    /* A save picked when it's closed starts empty */
    if (!(flags & SDL_STORAGE_SLOT_DIALOG_SAVE) || (flags & SDL_STORAGE_SLOT_DIALOG_LOAD)) {
        if (!PS3_Load(storage)) {
            PS3_FreeEntries(storage);
            SDL_free(storage);
            return NULL;
        }
    }

    result = SDL_OpenStorageWithSlot(&PS3_user_iface, &PS3_slot_iface, storage);
    if (!result) {
        PS3_FreeEntries(storage);
        SDL_free(storage);
    }
    return result;
}

static SDL_Storage *PS3_User_Create(const char *org, const char *app, Uint32 props)
{
    return PS3_User_CreateSlot(org, app, PS3_DEFAULT_SLOT, 0);
}

UserStorageBootStrap PRIVATE_userbootstrap = {
    "ps3",
    "PS3 save data",
    PS3_User_Create,
    PS3_User_CreateSlot,
    SDL_TRUE, /* has_slot_dialogs */
    SDL_TRUE  /* no_fallback: a failed load mustn't open files instead */
};

#endif /* SDL_STORAGE_PRIVATE && __PS3__ */

/* vi: set ts=4 sw=4 expandtab: */
