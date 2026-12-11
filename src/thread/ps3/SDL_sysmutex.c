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

#ifdef SDL_THREAD_PS3

/* Recursive lv2 mutexes */

#include <sys/synchronization.h>
#include <sys/return_code.h>

#include "SDL_thread.h"

struct SDL_mutex
{
    sys_mutex_t id;
};

SDL_mutex *SDL_CreateMutex(void)
{
    SDL_mutex *mutex;
    sys_mutex_attribute_t attr;

    mutex = (SDL_mutex *)SDL_calloc(1, sizeof(*mutex));
    if (!mutex) {
        SDL_OutOfMemory();
        return NULL;
    }

    sys_mutex_attribute_initialize(attr);
    attr.attr_recursive = SYS_SYNC_RECURSIVE;
    sys_mutex_attribute_name_set(attr.name, "SDLmutex");

    if (sys_mutex_create(&mutex->id, &attr) != CELL_OK) {
        SDL_free(mutex);
        SDL_SetError("sys_mutex_create() failed");
        return NULL;
    }
    return mutex;
}

void SDL_DestroyMutex(SDL_mutex *mutex)
{
    if (mutex) {
        sys_mutex_destroy(mutex->id);
        SDL_free(mutex);
    }
}

int SDL_LockMutex(SDL_mutex *mutex) SDL_NO_THREAD_SAFETY_ANALYSIS /* clang doesn't know about NULL mutexes */
{
    if (!mutex) {
        return 0;
    }
    if (sys_mutex_lock(mutex->id, 0) != CELL_OK) {
        return SDL_SetError("sys_mutex_lock() failed");
    }
    return 0;
}

int SDL_TryLockMutex(SDL_mutex *mutex)
{
    int result;

    if (!mutex) {
        return 0;
    }
    result = sys_mutex_trylock(mutex->id);
    if (result == CELL_OK) {
        return 0;
    }
    if (result == EBUSY) {
        return SDL_MUTEX_TIMEDOUT;
    }
    return SDL_SetError("sys_mutex_trylock() failed");
}

int SDL_UnlockMutex(SDL_mutex *mutex) SDL_NO_THREAD_SAFETY_ANALYSIS /* clang doesn't know about NULL mutexes */
{
    if (!mutex) {
        return 0;
    }
    if (sys_mutex_unlock(mutex->id) != CELL_OK) {
        return SDL_SetError("sys_mutex_unlock() failed");
    }
    return 0;
}

#endif /* SDL_THREAD_PS3 */

/* vi: set ts=4 sw=4 expandtab: */
