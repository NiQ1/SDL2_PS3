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

/* lv2 semaphores; condition variables are built on these by
   thread/generic/SDL_syscond.c */

#include <sys/synchronization.h>
#include <sys/return_code.h>

#include "SDL_thread.h"

struct SDL_semaphore
{
    sys_semaphore_t id;
};

SDL_sem *SDL_CreateSemaphore(Uint32 initial_value)
{
    SDL_sem *sem;
    sys_semaphore_attribute_t attr;

    sem = (SDL_sem *)SDL_calloc(1, sizeof(*sem));
    if (!sem) {
        SDL_OutOfMemory();
        return NULL;
    }

    sys_semaphore_attribute_initialize(attr);
    sys_semaphore_attribute_name_set(attr.name, "SDLsem");

    if (sys_semaphore_create(&sem->id, &attr, (sys_semaphore_value_t)initial_value, SDL_MAX_SINT32) != CELL_OK) {
        SDL_free(sem);
        SDL_SetError("sys_semaphore_create() failed");
        return NULL;
    }
    return sem;
}

void SDL_DestroySemaphore(SDL_sem *sem)
{
    if (sem) {
        sys_semaphore_destroy(sem->id);
        SDL_free(sem);
    }
}

int SDL_SemTryWait(SDL_sem *sem)
{
    int result;

    if (!sem) {
        return SDL_InvalidParamError("sem");
    }
    result = sys_semaphore_trywait(sem->id);
    if (result == CELL_OK) {
        return 0;
    }
    if (result == EBUSY) {
        return SDL_MUTEX_TIMEDOUT;
    }
    return SDL_SetError("sys_semaphore_trywait() failed");
}

int SDL_SemWaitTimeout(SDL_sem *sem, Uint32 timeout)
{
    usecond_t usec;
    int result;

    if (!sem) {
        return SDL_InvalidParamError("sem");
    }
    if (timeout == 0) {
        return SDL_SemTryWait(sem);
    }

    /* A timeout of 0 means forever for lv2 */
    usec = (timeout == SDL_MUTEX_MAXWAIT) ? 0 : (usecond_t)timeout * 1000;
    result = sys_semaphore_wait(sem->id, usec);
    if (result == CELL_OK) {
        return 0;
    }
    if (result == ETIMEDOUT) {
        return SDL_MUTEX_TIMEDOUT;
    }
    return SDL_SetError("sys_semaphore_wait() failed");
}

int SDL_SemWait(SDL_sem *sem)
{
    return SDL_SemWaitTimeout(sem, SDL_MUTEX_MAXWAIT);
}

Uint32 SDL_SemValue(SDL_sem *sem)
{
    sys_semaphore_value_t value = 0;

    if (!sem) {
        SDL_InvalidParamError("sem");
        return 0;
    }
    sys_semaphore_get_value(sem->id, &value);
    return (value > 0) ? (Uint32)value : 0;
}

int SDL_SemPost(SDL_sem *sem)
{
    if (!sem) {
        return SDL_InvalidParamError("sem");
    }
    if (sys_semaphore_post(sem->id, 1) != CELL_OK) {
        return SDL_SetError("sys_semaphore_post() failed");
    }
    return 0;
}

#endif /* SDL_THREAD_PS3 */

/* vi: set ts=4 sw=4 expandtab: */
