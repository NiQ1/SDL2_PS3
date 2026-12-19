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

/* System dependent filesystem routines

   Paths come from the game content utility, as the PS3 requires: the base
   path is the booted game's USRDIR (the program's directory when it's
   started from the debugger), and the pref path is in general game data,
   /dev_hdd0/game/<name>/USRDIR/<org>/<app>/, which the XMB's Game Data
   Utility lists. Save data can't be used: only the save data utility may
   access it, not the file functions games use with these paths. */

#include "SDL_error.h"
#include "SDL_filesystem.h"
#include "SDL_hints.h"
#include "SDL_atomic.h"
#include "SDL_ps3filesystem.h"

#include <cell/sysmodule.h>
#include <sysutil/sysutil_gamecontent.h>
#include <sys/stat.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

/* Added to the title ID to name the game data: without it, it would be the
   HDD boot game's own directory */
#define PS3_GAMEDATA_SUFFIX "SDL"
/* For a game without a PARAM.SFO, run from the debugger */
#define PS3_DEFAULT_TITLE_ID "SDL000000"

static SDL_SpinLock ps3_lock;
static char *ps3_base_path;
static char *ps3_gamedata_path;
static SDL_bool ps3_checked_boot;

/* Boot information, read once */
static char ps3_title[CELL_GAME_SYSP_TITLE_SIZE];
static char ps3_title_id[CELL_GAME_SYSP_TITLEID_SIZE];
static char ps3_version[CELL_GAME_SYSP_VERSION_SIZE];
static char ps3_content_path[CELL_GAME_PATH_MAX]; /* the booted game's ICON0.PNG and so on */

static SDL_bool PS3_LoadGameModule(void)
{
    if (cellSysmoduleIsLoaded(CELL_SYSMODULE_SYSUTIL_GAME) == CELL_SYSMODULE_LOADED) {
        return SDL_FALSE;
    }
    return (cellSysmoduleLoadModule(CELL_SYSMODULE_SYSUTIL_GAME) == CELL_OK) ? SDL_TRUE : SDL_FALSE;
}

static void PS3_UnloadGameModule(SDL_bool loaded)
{
    if (loaded) {
        cellSysmoduleUnloadModule(CELL_SYSMODULE_SYSUTIL_GAME);
    }
}

/* Gets the booted game's path and PARAM.SFO parameters. Must be called with
   ps3_lock held and the game module loaded. */
static void PS3_CheckBoot(void)
{
    unsigned int type = 0, attributes = 0;
    CellGameContentSize size;
    char dir_name[CELL_GAME_DIRNAME_SIZE];
    char content_info_path[CELL_GAME_PATH_MAX];
    char usrdir_path[CELL_GAME_PATH_MAX];
    int result;

    if (ps3_checked_boot) {
        return;
    }
    ps3_checked_boot = SDL_TRUE;

    SDL_zero(size);
    result = cellGameBootCheck(&type, &attributes, &size, dir_name);
    if (result != CELL_GAME_RET_OK) {
        SDL_SetError("cellGameBootCheck() failed: 0x%.8x", result);
        return;
    }

    /* There's no PARAM.SFO when the program is started from the debugger */
    if (cellGameGetParamString(CELL_GAME_PARAMID_TITLE_ID, ps3_title_id, sizeof(ps3_title_id)) != CELL_GAME_RET_OK) {
        ps3_title_id[0] = '\0';
    }
    if (cellGameGetParamString(CELL_GAME_PARAMID_TITLE, ps3_title, sizeof(ps3_title)) != CELL_GAME_RET_OK) {
        ps3_title[0] = '\0';
    }
    if (cellGameGetParamString(CELL_GAME_PARAMID_VERSION, ps3_version, sizeof(ps3_version)) != CELL_GAME_RET_OK) {
        ps3_version[0] = '\0';
    }

    result = cellGameContentPermit(content_info_path, usrdir_path);
    if (result != CELL_GAME_RET_OK) {
        SDL_SetError("cellGameContentPermit() failed: 0x%.8x", result);
        return;
    }
    SDL_strlcpy(ps3_content_path, content_info_path, sizeof(ps3_content_path));
    if (SDL_asprintf(&ps3_base_path, "%s/", usrdir_path) < 0) {
        ps3_base_path = NULL;
    }
}

void PS3_GetBootInfo(const char **title_id, const char **title, const char **content_path)
{
    SDL_bool loaded;

    SDL_AtomicLock(&ps3_lock);
    loaded = PS3_LoadGameModule();
    PS3_CheckBoot();
    PS3_UnloadGameModule(loaded);
    SDL_AtomicUnlock(&ps3_lock);
    *title_id = ps3_title_id[0] ? ps3_title_id : PS3_DEFAULT_TITLE_ID;
    *title = ps3_title;
    *content_path = ps3_content_path;
}

char *SDL_GetBasePath(void)
{
    char *result = NULL;
    SDL_bool loaded;

    SDL_AtomicLock(&ps3_lock);
    loaded = PS3_LoadGameModule();
    PS3_CheckBoot();
    PS3_UnloadGameModule(loaded);
    if (ps3_base_path) {
        result = SDL_strdup(ps3_base_path);
    }
    SDL_AtomicUnlock(&ps3_lock);
    return result;
}

/* Game data names are a product code and up to 22 more numerals, capital
   letters, underscores and hyphens */
static SDL_bool PS3_IsValidGameDataName(const char *name)
{
    size_t i, length = SDL_strlen(name);

    if (length < 9 || length >= CELL_GAME_DIRNAME_SIZE) {
        return SDL_FALSE;
    }
    for (i = 0; i < length; ++i) {
        const char c = name[i];
        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || c == '_' || c == '-')) {
            return SDL_FALSE;
        }
    }
    return SDL_TRUE;
}

/* Copies the booted game's icon, if it has one, into a game data directory,
   so the XMB shows it with the game data. Quietly does nothing otherwise. */
static void PS3_CopyIcon(const char *dir)
{
    char from[CELL_GAME_PATH_MAX + 16], to[CELL_GAME_PATH_MAX + 16];
    FILE *in, *out;
    char buf[4096];
    size_t n;

    if (!ps3_content_path[0]) {
        return;
    }
    SDL_snprintf(from, sizeof(from), "%s/ICON0.PNG", ps3_content_path);
    SDL_snprintf(to, sizeof(to), "%s/ICON0.PNG", dir);
    in = fopen(from, "rb");
    if (!in) {
        return;
    }
    out = fopen(to, "wb");
    if (out) {
        while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
            if (fwrite(buf, 1, n, out) != n) {
                break;
            }
        }
        fclose(out);
    }
    fclose(in);
}

/* Finds the game data, creating it if needed (SDL_GetPrefPath() creates
   what it returns, as on other platforms, so the game can write there; see
   README.PS3). Must be called with ps3_lock held and the game module
   loaded. */
static void PS3_GetGameData(const char *app)
{
    const char *hint = SDL_GetHint(SDL_HINT_PS3_GAMEDATA);
    char dir_name[CELL_GAME_DIRNAME_SIZE];
    char content_info_path[CELL_GAME_PATH_MAX];
    char usrdir_path[CELL_GAME_PATH_MAX];
    CellGameContentSize size;
    int result;

    if (hint && *hint) {
        if (!PS3_IsValidGameDataName(hint)) {
            SDL_SetError("Invalid game data name '%s'", hint);
            return;
        }
        SDL_strlcpy(dir_name, hint, sizeof(dir_name));
    } else {
        SDL_snprintf(dir_name, sizeof(dir_name), "%s" PS3_GAMEDATA_SUFFIX,
                     ps3_title_id[0] ? ps3_title_id : PS3_DEFAULT_TITLE_ID);
    }

    SDL_zero(size);
    result = cellGameDataCheck(CELL_GAME_GAMETYPE_GAMEDATA, dir_name, &size);
    if (result == CELL_GAME_RET_NONE) {
        CellGameSetInitParams init;
        char tmp_content_info_path[CELL_GAME_PATH_MAX];
        char tmp_usrdir_path[CELL_GAME_PATH_MAX];

        /* The XMB shows the game's title, or the application's name */
        SDL_zero(init);
        SDL_strlcpy(init.title, ps3_title[0] ? ps3_title : app, sizeof(init.title));
        SDL_memcpy(init.titleId, dir_name, CELL_GAME_SYSP_TITLEID_SIZE - 1);
        SDL_strlcpy(init.version, ps3_version[0] ? ps3_version : "01.00", sizeof(init.version));
        result = cellGameCreateGameData(&init, tmp_content_info_path, tmp_usrdir_path);
        if (result != CELL_GAME_RET_OK) {
            /* The access still has to be ended */
            cellGameContentPermit(content_info_path, usrdir_path);
            SDL_SetError("cellGameCreateGameData() failed: 0x%.8x", result);
            return;
        }
        /* What's put in the temporary directory goes with the game data */
        PS3_CopyIcon(tmp_content_info_path);
    } else if (result != CELL_GAME_RET_OK) {
        SDL_SetError("cellGameDataCheck() failed: 0x%.8x", result);
        return;
    }

    result = cellGameContentPermit(content_info_path, usrdir_path);
    if (result != CELL_GAME_RET_OK) {
        SDL_SetError("cellGameContentPermit() failed: 0x%.8x", result);
        return;
    }
    if (SDL_asprintf(&ps3_gamedata_path, "%s/", usrdir_path) < 0) {
        ps3_gamedata_path = NULL;
    }
}

static int PS3_MakeDirectory(const char *path)
{
    if (mkdir(path, 0777) != 0 && errno != EEXIST) {
        return SDL_SetError("Couldn't create directory '%s': %s", path, strerror(errno));
    }
    return 0;
}

char *SDL_GetPrefPath(const char *org, const char *app)
{
    char *result = NULL;
    SDL_bool loaded;

    if (!app) {
        SDL_InvalidParamError("app");
        return NULL;
    }
    if (!org) {
        org = "";
    }

    SDL_AtomicLock(&ps3_lock);
    if (!ps3_gamedata_path) {
        loaded = PS3_LoadGameModule();
        PS3_CheckBoot();
        PS3_GetGameData(app);
        PS3_UnloadGameModule(loaded);
    }
    if (ps3_gamedata_path) {
        /* <game data>/<org>/<app>/, or <game data>/<app>/ without org */
        if (*org) {
            if (SDL_asprintf(&result, "%s%s/", ps3_gamedata_path, org) < 0) {
                result = NULL;
            } else if (PS3_MakeDirectory(result) < 0) {
                SDL_free(result);
                result = NULL;
            } else {
                SDL_free(result);
                if (SDL_asprintf(&result, "%s%s/%s/", ps3_gamedata_path, org, app) < 0) {
                    result = NULL;
                }
            }
        } else if (SDL_asprintf(&result, "%s%s/", ps3_gamedata_path, app) < 0) {
            result = NULL;
        }
        if (result && PS3_MakeDirectory(result) < 0) {
            SDL_free(result);
            result = NULL;
        }
    }
    SDL_AtomicUnlock(&ps3_lock);
    return result;
}

#endif /* SDL_FILESYSTEM_PS3 */

/* vi: set ts=4 sw=4 expandtab: */
