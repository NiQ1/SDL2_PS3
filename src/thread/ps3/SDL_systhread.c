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

/* PS3 thread management routines for SDL, using PPU threads */

#include <sys/ppu_thread.h>
#include <sys/return_code.h>

#include "SDL_thread.h"
#include "../SDL_systhread.h"
#include "../SDL_thread_c.h"

#define PS3_THREAD_STACK_SIZE_MIN     0x4000  /* 16 KiB */
#define PS3_THREAD_STACK_SIZE_DEFAULT 0x20000 /* 128 KiB */
#define PS3_THREAD_NAME_MAX           28

/* PPU thread priorities go from 0 (highest) to 3071 (lowest); the main
   thread usually runs at 1000 */
#define PS3_THREAD_PRIORITY_LOW           1500
#define PS3_THREAD_PRIORITY_NORMAL        1000
#define PS3_THREAD_PRIORITY_HIGH          900
#define PS3_THREAD_PRIORITY_TIME_CRITICAL 500

static void ThreadEntry(uint64_t arg)
{
    SDL_RunThread((SDL_Thread *)(uintptr_t)arg);
    sys_ppu_thread_exit(0);
}

int SDL_SYS_CreateThread(SDL_Thread *thread)
{
    char thread_name[PS3_THREAD_NAME_MAX];
    size_t stack_size = PS3_THREAD_STACK_SIZE_DEFAULT;
    sys_ppu_thread_t self;
    int priority = PS3_THREAD_PRIORITY_NORMAL;

    SDL_strlcpy(thread_name, thread->name ? thread->name : "SDL thread", sizeof(thread_name));

    if (thread->stacksize) {
        stack_size = SDL_max(thread->stacksize, PS3_THREAD_STACK_SIZE_MIN);
    }

    /* New threads start with the priority of the calling thread */
    if (sys_ppu_thread_get_id(&self) == CELL_OK) {
        sys_ppu_thread_get_priority(self, &priority);
    }

    if (sys_ppu_thread_create(&thread->handle, ThreadEntry, (uint64_t)(uintptr_t)thread,
                              priority, stack_size, SYS_PPU_THREAD_CREATE_JOINABLE, thread_name) != CELL_OK) {
        return SDL_SetError("sys_ppu_thread_create() failed");
    }
    return 0;
}

void SDL_SYS_SetupThread(const char *name)
{
    /* The name is set when the thread is created */
}

SDL_threadID SDL_ThreadID(void)
{
    sys_ppu_thread_t id = 0;
    sys_ppu_thread_get_id(&id);
    return (SDL_threadID)id;
}

void SDL_SYS_WaitThread(SDL_Thread *thread)
{
    uint64_t status;
    sys_ppu_thread_join(thread->handle, &status);
}

void SDL_SYS_DetachThread(SDL_Thread *thread)
{
    sys_ppu_thread_detach(thread->handle);
}

int SDL_SYS_SetThreadPriority(SDL_ThreadPriority priority)
{
    sys_ppu_thread_t self;
    int value;

    switch (priority) {
    case SDL_THREAD_PRIORITY_LOW:
        value = PS3_THREAD_PRIORITY_LOW;
        break;
    case SDL_THREAD_PRIORITY_HIGH:
        value = PS3_THREAD_PRIORITY_HIGH;
        break;
    case SDL_THREAD_PRIORITY_TIME_CRITICAL:
        value = PS3_THREAD_PRIORITY_TIME_CRITICAL;
        break;
    default:
        value = PS3_THREAD_PRIORITY_NORMAL;
        break;
    }

    if (sys_ppu_thread_get_id(&self) != CELL_OK ||
        sys_ppu_thread_set_priority(self, value) != CELL_OK) {
        return SDL_SetError("sys_ppu_thread_set_priority() failed");
    }
    return 0;
}

#endif /* SDL_THREAD_PS3 */

/* vi: set ts=4 sw=4 expandtab: */
