/*
  teststorage: checks SDL_storage.h: title storage, and user storage in
  save slots, saved and loaded back.

  With no arguments, it runs the checks that need no player. These show
  the system's dialogs, for the player to answer:

    dialogsave   saves to a slot the player picks in the save list
    dialogload   loads a slot the player picks, and checks it
    confirmsave  saves the "CONFIRM" slot, asking first
    confirmload  loads the "CONFIRM" slot, asking first
    nokey        loads protected data without its key, which fails with the
                 system's error message
    makebroken   saves the "BROKEN" slot, to be damaged from outside
    loadbroken   loads the damaged slot (the system says so), and replaces it

  NAME=value arguments set hints, such as SDL_STORAGE_ICON.

  The exit code is the number of failed checks.

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely.
*/
#include "SDL.h"

#define ORG "SDL Test"
#define APP "teststorage"
#define SECURE_ID "000102030405060708090A0B0C0D0E0F"

static int failures = 0;
static SDL_Renderer *renderer = NULL;

static void Check(SDL_bool ok, const char *what)
{
    SDL_Log("STORAGE %s %s%s%s", ok ? "ok    " : "FAILED", what, ok ? "" : ": ", ok ? "" : SDL_GetError());
    if (!ok) {
        ++failures;
    }
}

/* Something on screen behind the system's dialogs */
static void Draw(Uint8 r, Uint8 g, Uint8 b)
{
    if (renderer) {
        SDL_SetRenderDrawColor(renderer, r, g, b, 255);
        SDL_RenderClear(renderer);
        SDL_RenderPresent(renderer);
    }
    SDL_PumpEvents();
}

static SDL_bool FileIs(SDL_Storage *storage, const char *path, const char *text)
{
    Uint64 size = 0;
    char buffer[256];

    if (!SDL_GetStorageFileSize(storage, path, &size) || size != SDL_strlen(text) || size >= sizeof(buffer)) {
        return SDL_FALSE;
    }
    if (!SDL_ReadStorageFile(storage, path, buffer, size)) {
        return SDL_FALSE;
    }
    buffer[size] = '\0';
    return (SDL_strcmp(buffer, text) == 0) ? SDL_TRUE : SDL_FALSE;
}

static SDL_bool WriteText(SDL_Storage *storage, const char *path, const char *text)
{
    return SDL_WriteStorageFile(storage, path, text, SDL_strlen(text));
}

static SDL_bool IsDirectory(SDL_Storage *storage, const char *path)
{
    SDL_PathInfo info;
    return (SDL_GetStoragePathInfo(storage, path, &info) && info.type == SDL_PATHTYPE_DIRECTORY) ? SDL_TRUE : SDL_FALSE;
}

static SDL_bool Exists(SDL_Storage *storage, const char *path)
{
    return SDL_GetStoragePathInfo(storage, path, NULL);
}

typedef struct EnumData
{
    int count;
    char names[512];
} EnumData;

static SDL_EnumerationResult SDLCALL CollectNames(void *userdata, const char *dirname, const char *fname)
{
    EnumData *data = (EnumData *)userdata;
    data->count++;
    SDL_strlcat(data->names, "[", sizeof(data->names));
    SDL_strlcat(data->names, dirname, sizeof(data->names));
    SDL_strlcat(data->names, fname, sizeof(data->names));
    SDL_strlcat(data->names, "]", sizeof(data->names));
    return SDL_ENUM_CONTINUE;
}

/* Removes everything in a storage, deepest first */
static SDL_EnumerationResult SDLCALL RemoveAll(void *userdata, const char *dirname, const char *fname)
{
    SDL_Storage *storage = (SDL_Storage *)userdata;
    char *path = NULL;

    SDL_asprintf(&path, "%s%s", dirname, fname);
    if (IsDirectory(storage, path)) {
        SDL_EnumerateStorageDirectory(storage, path, RemoveAll, storage);
    }
    SDL_RemoveStoragePath(storage, path);
    SDL_free(path);
    return SDL_ENUM_CONTINUE;
}

static void TestTitleStorage(void)
{
    SDL_Storage *title = SDL_OpenTitleStorage(NULL, 0);
    EnumData data;
    Uint64 size = 0;
#ifdef __PS3__
    const char *program = "teststorage.self";
#elif defined(__XBOX360__)
    const char *program = "teststorage.xex";
#elif defined(_WIN32)
    const char *program = "teststorage.exe";
#else
    const char *program = "teststorage";
#endif

    Check(title != NULL, "SDL_OpenTitleStorage");
    if (!title) {
        return;
    }
    Check(SDL_StorageReady(title), "title storage is ready");
    SDL_zero(data);
    Check(SDL_EnumerateStorageDirectory(title, NULL, CollectNames, &data) && data.count > 0, "title storage lists its root");
    Check(SDL_GetStorageFileSize(title, program, &size) && size > 0, "the program is in title storage");
    if (size > 0) {
        void *buffer = SDL_malloc((size_t)size);
        Check(buffer && SDL_ReadStorageFile(title, program, buffer, size), "title storage reads the program");
        SDL_free(buffer);
    }
    Check(!SDL_WriteStorageFile(title, "x.txt", "x", 1), "title storage is read-only");
    Check(SDL_CloseStorage(title), "SDL_CloseStorage of title storage");
}

static void TestSlot(void)
{
    SDL_Storage *user;
    EnumData data;
    char **list;
    int count = 0;
    Uint64 space;

    /* Start empty */
    user = SDL_OpenUserStorageSlot(ORG, APP, "Test1", 0);
    Check(user != NULL, "SDL_OpenUserStorageSlot");
    if (!user) {
        return;
    }
    SDL_Log("STORAGE slot name: %s", SDL_GetStorageSlot(user) ? SDL_GetStorageSlot(user) : "(none)");
    Check(SDL_GetStorageSlot(user) && SDL_strcasecmp(SDL_GetStorageSlot(user), "Test1") == 0, "SDL_GetStorageSlot");
    SDL_EnumerateStorageDirectory(user, NULL, RemoveAll, user);
    SDL_zero(data);
    Check(SDL_EnumerateStorageDirectory(user, NULL, CollectNames, &data) && data.count == 0, "the slot can be emptied");

    space = SDL_GetStorageSpaceRemaining(user);
    SDL_Log("STORAGE space remaining: %" SDL_PRIu64, space);
    Check(space > 0, "SDL_GetStorageSpaceRemaining");

    Check(WriteText(user, "settings.txt", "volume=7"), "write a file");
    Check(SDL_CreateStorageDirectory(user, "saves"), "create a directory");
    Check(SDL_CreateStorageDirectory(user, "saves/old"), "create a directory in it");
    Check(WriteText(user, "saves/one.sav", "first"), "write a file in it");
    Check(WriteText(user, "saves/two.sav", "second"), "write another");
    Check(WriteText(user, "empty.bin", ""), "write an empty file");
    Check(SDL_CopyStorageFile(user, "saves/one.sav", "saves/old/copy.sav"), "copy a file");
    Check(SDL_RenameStoragePath(user, "saves/two.sav", "saves/renamed.sav"), "rename a file");
    Check(!Exists(user, "saves/two.sav"), "the old name is gone");
    Check(!SDL_RemoveStoragePath(user, "saves"), "a directory with files can't be removed");
    Check(SDL_SetStorageSaveInfo(user, NULL, "Test slot 1", "Saved by teststorage"), "SDL_SetStorageSaveInfo");
    Draw(0, 0, 128);
    Check(SDL_CloseStorage(user), "save the slot");

    /* Load it back */
    Draw(0, 64, 128);
    user = SDL_OpenUserStorageSlot(ORG, APP, "TEST1", 0);
    Check(user != NULL, "open the slot again");
    if (!user) {
        return;
    }
    Check(FileIs(user, "settings.txt", "volume=7"), "the file is there");
    Check(FileIs(user, "saves/one.sav", "first"), "the file in the directory is there");
    Check(FileIs(user, "saves/renamed.sav", "second"), "the renamed file is there");
    Check(FileIs(user, "saves/old/copy.sav", "first"), "the copy is there");
    Check(FileIs(user, "empty.bin", ""), "the empty file is there");
    Check(IsDirectory(user, "saves/old"), "the directories are there");
    SDL_zero(data);
    Check(SDL_EnumerateStorageDirectory(user, "saves", CollectNames, &data) && data.count == 3, "list a directory");
    SDL_Log("STORAGE saves/ has %s", data.names);
    list = SDL_GlobStorageDirectory(user, NULL, "*.sav", 0, &count);
    Check(list && count == 0, "glob *.sav doesn't enter directories");
    SDL_free(list);
    list = SDL_GlobStorageDirectory(user, NULL, "saves/*.SAV", SDL_GLOB_CASEINSENSITIVE, &count);
    Check(list && count == 2, "glob saves/*.SAV, case-insensitive");
    SDL_free(list);
    list = SDL_GlobStorageDirectory(user, "saves", NULL, 0, &count);
    Check(list && count == 4, "glob everything in saves");
    SDL_free(list);

    /* Change it */
    Check(SDL_RemoveStoragePath(user, "saves/old/copy.sav"), "remove a file");
    Check(SDL_RemoveStoragePath(user, "saves/old"), "remove the empty directory");
    Check(WriteText(user, "settings.txt", "volume=3"), "overwrite a file");
    Check(!WriteText(user, "deep/er/file.txt", "deep"), "writing doesn't create directories");
    Check(SDL_CreateStorageDirectory(user, "deep/er"), "create directories in one go");
    Check(WriteText(user, "deep/er/file.txt", "deep"), "write into them");
    Check(!SDL_RenameStoragePath(user, "settings.txt", "nowhere/settings.txt"), "renaming doesn't create directories");
    Check(SDL_RenameStoragePath(user, "deep", "deeper"), "rename a directory");
    Check(SDL_CloseStorage(user), "save the changes");

    user = SDL_OpenUserStorageSlot(ORG, APP, "Test1", 0);
    Check(user != NULL, "open the slot a third time");
    if (!user) {
        return;
    }
    Check(!Exists(user, "saves/old"), "the removed directory is gone");
    Check(FileIs(user, "settings.txt", "volume=3"), "the overwritten file changed");
    Check(FileIs(user, "deeper/er/file.txt", "deep"), "the renamed directory has its files");
    Check(!Exists(user, "deep"), "the old directory name is gone");
    /* Nothing changed: closing doesn't save */
    Check(SDL_CloseStorage(user), "close without changes");
}

static void TestDefaultStorage(void)
{
    SDL_Storage *user = SDL_OpenUserStorage(ORG, APP, 0);
    Check(user != NULL, "SDL_OpenUserStorage");
    if (!user) {
        return;
    }
    Check(SDL_StorageReady(user), "user storage is ready");
    Check(WriteText(user, "default.txt", "default storage"), "write to the default storage");
    Check(SDL_CloseStorage(user), "save the default storage");
    user = SDL_OpenUserStorage(ORG, APP, 0);
    Check(user && FileIs(user, "default.txt", "default storage"), "the default storage kept it");
    if (user) {
        Check(SDL_CloseStorage(user), "close the default storage");
    }
}

static void TestMissingSlot(void)
{
    SDL_Storage *user;
    EnumData data;
    char name[32];
    Uint32 start;

    /* A slot that has never been saved opens empty, without a dialog */
    SDL_snprintf(name, sizeof(name), "NEW%u", (unsigned int)SDL_GetTicks());
    start = SDL_GetTicks();
    user = SDL_OpenUserStorageSlot(ORG, APP, name, 0);
    SDL_Log("STORAGE opening a new slot took %u ms", (unsigned int)(SDL_GetTicks() - start));
    Check(user != NULL, "open a slot that doesn't exist");
    if (user) {
        SDL_zero(data);
        Check(SDL_EnumerateStorageDirectory(user, NULL, CollectNames, &data) && data.count == 0, "it's empty");
        /* Nothing written: nothing saved */
        Check(SDL_CloseStorage(user), "close it");
    }
    Check(SDL_OpenUserStorageSlot(ORG, APP, "bad/name", 0) == NULL, "slot names can't have '/'");
    Check(SDL_OpenUserStorageSlot(ORG, APP, "ThisNameIsTooLong", 0) == NULL, "slot names are up to 16 characters");
}

static void TestSecure(void)
{
    SDL_Storage *user;

    SDL_SetHint(SDL_HINT_PS3_SAVEDATA_SECUREFILEID, SECURE_ID);
    user = SDL_OpenUserStorageSlot(ORG, APP, "Secure", 0);
    Check(user != NULL, "open a slot with a protection key");
    if (user) {
        Check(WriteText(user, "secret.txt", "protected"), "write to it");
        Check(SDL_CloseStorage(user), "save it protected");
    }
    user = SDL_OpenUserStorageSlot(ORG, APP, "Secure", 0);
    Check(user && FileIs(user, "secret.txt", "protected"), "load it with the key");
    if (user) {
        SDL_CloseStorage(user);
    }
    SDL_SetHint(SDL_HINT_PS3_SAVEDATA_SECUREFILEID, NULL);
}

static void TestFolderCopy(void)
{
    SDL_Storage *user, *copy;
    char *pref = SDL_GetPrefPath(ORG, APP);
    char *folder = NULL;

    if (!pref) {
        /* The Xbox 360 has none; the program's folder is writable on a
           devkit */
        pref = SDL_GetBasePath();
    }
    if (!pref) {
        Check(SDL_FALSE, "SDL_GetPrefPath for the folder copy");
        return;
    }
    SDL_asprintf(&folder, "%scopied", pref);
    SDL_free(pref);

    user = SDL_OpenUserStorageSlot(ORG, APP, "Test1", 0);
    Check(user != NULL, "open the slot to copy out");
    if (user) {
        Check(SDL_CopyStorageToFolder(user, NULL, folder), "SDL_CopyStorageToFolder");
        SDL_CloseStorage(user);
    }
    copy = SDL_OpenUserStorageSlot(ORG, APP, "Copy", 0);
    Check(copy != NULL, "open a slot to copy into");
    if (copy) {
        SDL_EnumerateStorageDirectory(copy, NULL, RemoveAll, copy);
        Check(SDL_CopyFolderToStorage(copy, folder, "in"), "SDL_CopyFolderToStorage");
        Check(FileIs(copy, "in/settings.txt", "volume=3"), "the copy has the file");
        Check(FileIs(copy, "in/deeper/er/file.txt", "deep"), "the copy has the file in directories");
        Check(SDL_CloseStorage(copy), "save the copy");
    }
    SDL_free(folder);
}

/* For damaged save data: "makebroken" saves the "BROKEN" slot, which is
   then damaged from outside (games can't write save data files), and
   "loadbroken" loads it, which shows the system's error message: it opens
   empty, and saving it again replaces it */
static void TestMakeBroken(void)
{
    SDL_Storage *user = SDL_OpenUserStorageSlot(ORG, APP, "BROKEN", 0);

    Check(user != NULL, "open the slot to damage");
    if (user) {
        Check(WriteText(user, "state.txt", "before"), "write to it");
        Check(SDL_CloseStorage(user), "save it");
    }
}

static void TestLoadBroken(void)
{
    SDL_Storage *user = SDL_OpenUserStorageSlot(ORG, APP, "BROKEN", 0);
    EnumData data;

    Check(user != NULL, "the damaged slot opens");
    if (!user) {
        return;
    }
    SDL_zero(data);
    Check(SDL_EnumerateStorageDirectory(user, NULL, CollectNames, &data) && data.count == 0, "it's empty");
    Check(WriteText(user, "state.txt", "after"), "write to it again");
    Check(SDL_CloseStorage(user), "save it again");
    user = SDL_OpenUserStorageSlot(ORG, APP, "BROKEN", 0);
    Check(user && FileIs(user, "state.txt", "after"), "it was replaced");
    if (user) {
        SDL_CloseStorage(user);
    }
}

static void TestDialog(const char *which)
{
    SDL_Storage *user;

    Check(SDL_HasStorageSlotDialogs(), "SDL_HasStorageSlotDialogs");
    Draw(96, 0, 0);
    if (SDL_strcmp(which, "dialogsave") == 0) {
        user = SDL_OpenUserStorageSlot(ORG, APP, "SAVE", SDL_STORAGE_SLOT_DIALOG_SAVE);
        Check(user != NULL, "open for the save dialog");
        if (user) {
            char text[64];
            SDL_snprintf(text, sizeof(text), "saved at %u ms", (unsigned int)SDL_GetTicks());
            WriteText(user, "save.txt", text);
            SDL_SetStorageSaveInfo(user, NULL, "Dialog save", text);
            Check(SDL_CloseStorage(user), "save in the dialog");
        }
    } else if (SDL_strcmp(which, "dialogload") == 0) {
        user = SDL_OpenUserStorageSlot(ORG, APP, "SAVE", SDL_STORAGE_SLOT_DIALOG_LOAD);
        Check(user != NULL, "load in the dialog");
        if (user) {
            Uint64 size = 0;
            SDL_Log("STORAGE picked slot %s", SDL_GetStorageSlot(user));
            Check(SDL_GetStorageFileSize(user, "save.txt", &size) && size > 0, "the loaded save has its file");
            SDL_CloseStorage(user);
        }
    } else if (SDL_strcmp(which, "confirmsave") == 0) {
        user = SDL_OpenUserStorageSlot(ORG, APP, "CONFIRM", SDL_STORAGE_SLOT_CONFIRM_SAVE);
        Check(user != NULL, "open for the confirmed save");
        if (user) {
            WriteText(user, "save.txt", "confirmed");
            SDL_SetStorageSaveInfo(user, NULL, "Confirmed save", NULL);
            Check(SDL_CloseStorage(user), "confirmed save");
        }
    } else if (SDL_strcmp(which, "nokey") == 0) {
        /* Shows the system's error message */
        user = SDL_OpenUserStorageSlot(ORG, APP, "Secure", 0);
        Check(user == NULL, "protected data can't be loaded without the key");
        SDL_Log("STORAGE the error: %s", SDL_GetError());
        if (user) {
            SDL_CloseStorage(user);
        }
    } else if (SDL_strcmp(which, "makebroken") == 0) {
        TestMakeBroken();
    } else if (SDL_strcmp(which, "loadbroken") == 0) {
        TestLoadBroken();
    } else if (SDL_strcmp(which, "confirmload") == 0) {
        user = SDL_OpenUserStorageSlot(ORG, APP, "CONFIRM", SDL_STORAGE_SLOT_CONFIRM_LOAD);
        Check(user != NULL, "confirmed load");
        if (user) {
            Check(FileIs(user, "save.txt", "confirmed"), "the confirmed load has its file");
            SDL_CloseStorage(user);
        }
    }
    Draw(0, 0, 0);
}

int main(int argc, char *argv[])
{
    SDL_Window *window = NULL;
    const char *dialog = NULL;
    int i;

    for (i = 1; i < argc; ++i) {
        char *value = SDL_strchr(argv[i], '=');
        if (value) {
            *value++ = '\0';
            SDL_SetHint(argv[i], value);
            SDL_Log("STORAGE hint %s=%s", argv[i], value);
        } else {
            dialog = argv[i];
        }
    }
    if (SDL_Init(SDL_INIT_VIDEO) < 0) {
        SDL_Log("STORAGE SDL_Init failed: %s", SDL_GetError());
        return 1;
    }
    window = SDL_CreateWindow("teststorage", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 640, 360, 0);
    if (window) {
        renderer = SDL_CreateRenderer(window, -1, 0);
    }
    Draw(0, 0, 64);

    if (dialog) {
        TestDialog(dialog);
    } else {
        SDL_Log("STORAGE slot dialogs: %s", SDL_HasStorageSlotDialogs() ? "yes" : "no");
        TestTitleStorage();
        TestSlot();
        TestDefaultStorage();
        TestMissingSlot();
        TestSecure();
        TestFolderCopy();
        Check(SDL_OpenUserStorageSlot(ORG, APP, NULL, 0) == NULL, "a slot needs a name without dialogs");
#ifndef __PS3__
        Check(SDL_OpenUserStorageSlot(ORG, APP, "SAVE", SDL_STORAGE_SLOT_DIALOG_LOAD) == NULL, "no dialogs here");
#endif
    }

    SDL_Log("STORAGE %d failed", failures);
    if (renderer) {
        SDL_DestroyRenderer(renderer);
    }
    if (window) {
        SDL_DestroyWindow(window);
    }
    SDL_Quit();
    return failures;
}
