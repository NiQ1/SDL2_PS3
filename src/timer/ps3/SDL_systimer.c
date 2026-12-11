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

#ifdef SDL_TIMER_PS3

#include <sys/sys_time.h>
#include <sys/time_util.h>
#include <sys/timer.h>
#include <sys/ppu_thread.h>

#include "SDL_timer.h"
#include "../SDL_timer_c.h"

/* The PPU time base register runs at a fixed frequency reported by the
   kernel (79.8 MHz on retail consoles) and is monotonic, so it serves as
   both the tick source and the performance counter. */
static Uint64 start_ticks;
static Uint64 ticks_per_second;
static SDL_bool ticks_started = SDL_FALSE;

static Uint64 PS3_GetTimebase(void)
{
    Uint64 tb;
    SYS_TIMEBASE_GET(tb);
    return tb;
}

void SDL_TicksInit(void)
{
    if (ticks_started) {
        return;
    }
    ticks_started = SDL_TRUE;

    ticks_per_second = sys_time_get_timebase_frequency();
    start_ticks = PS3_GetTimebase();
}

void SDL_TicksQuit(void)
{
    ticks_started = SDL_FALSE;
}

Uint64 SDL_GetTicks64(void)
{
    if (!ticks_started) {
        SDL_TicksInit();
    }

    return ((PS3_GetTimebase() - start_ticks) * 1000) / ticks_per_second;
}

Uint64 SDL_GetPerformanceCounter(void)
{
    return PS3_GetTimebase();
}

Uint64 SDL_GetPerformanceFrequency(void)
{
    return sys_time_get_timebase_frequency();
}

void SDL_Delay(Uint32 ms)
{
    if (ms == 0) {
        /* Give other threads a chance to run */
        sys_ppu_thread_yield();
    } else {
        sys_timer_usleep((usecond_t)ms * 1000);
    }
}

#endif /* SDL_TIMER_PS3 */

/* vi: set ts=4 sw=4 expandtab: */
