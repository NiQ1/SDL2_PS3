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

#ifndef SDL_sysstorage_h_
#define SDL_sysstorage_h_

#include "../SDL_internal.h"

#include "SDL_storage.h"

/* What a storage implementation does beyond SDL_StorageInterface, for the
   functions SDL 3 doesn't have. Any of these can be NULL. */
typedef struct SDL_StorageSlotInterface
{
    /* The slot's name, or NULL if there's none yet */
    const char *(*get_slot)(void *userdata);

    /* The information to show with the save, any of which can be NULL */
    SDL_bool (*set_save_info)(void *userdata, const char *title, const char *subtitle, const char *detail);
} SDL_StorageSlotInterface;

typedef struct TitleStorageBootStrap
{
    const char *name;
    const char *desc;
    SDL_Storage *(*create)(const char *, Uint32);
} TitleStorageBootStrap;

typedef struct UserStorageBootStrap
{
    const char *name;
    const char *desc;
    SDL_Storage *(*create)(const char *, const char *, Uint32);
    /* SDL_OpenUserStorageSlot(): org, app, a valid slot name (or the start
       of one, or NULL, with dialogs) and flags */
    SDL_Storage *(*create_slot)(const char *, const char *, const char *, Uint32);
    /* Whether it shows the SDL_STORAGE_SLOT_* dialogs */
    SDL_bool has_slot_dialogs;
    /* Whether its failures are final: where it's available, a failure to
       open (a cancelled or failed load, say) mustn't fall back to the next
       driver, and its error is kept */
    SDL_bool no_fallback;
} UserStorageBootStrap;

/* Not all of these are available in a given build. Use #ifdefs, etc. */

extern TitleStorageBootStrap GENERIC_titlebootstrap;

extern UserStorageBootStrap GENERIC_userbootstrap;
/* A platform's own, with SDL_STORAGE_PRIVATE, as in SDL 3 */
extern UserStorageBootStrap PRIVATE_userbootstrap;

extern SDL_Storage *GENERIC_OpenFileStorage(const char *path);

/* SDL_OpenStorage() for an implementation with the slot functions */
extern SDL_Storage *SDL_OpenStorageWithSlot(const SDL_StorageInterface *iface, const SDL_StorageSlotInterface *slot_iface, void *userdata);

/* Up to this many letters, digits, underscores and hyphens */
#define SDL_STORAGE_SLOT_NAME_MAX 16

#endif /* SDL_sysstorage_h_ */

/* vi: set ts=4 sw=4 expandtab: */
