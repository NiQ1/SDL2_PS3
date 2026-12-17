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

#ifdef __PS3__

/* SDL's SPURS instance. SDL's SPU work (audio mixing and resampling) runs in
   it as SPURS tasks, and other libraries can add their workloads too, such
   as SDL_mixer's firmware MP3 decoder, so that they all share the same SPUs
   instead of each holding SPUs of their own. It's created when first asked
   for and finalized when the last user lets go. */

#include "SDL_system.h"
#include "SDL_atomic.h"
#include "SDL_error.h"

#include <stdlib.h>
#include <cell/spurs.h>

#define PS3_SPURS_SPUS         1    /* SPUs the instance holds */
#define PS3_SPURS_SPU_PRIORITY 100  /* of its SPU thread group */
#define PS3_SPURS_PPU_PRIORITY 1000 /* of its handler thread */

static SDL_SpinLock spurs_lock;
static CellSpurs *spurs;
static int spurs_refcount;

struct CellSpurs *SDL_PS3AcquireSPURS(void)
{
    CellSpurs *result = NULL;

    SDL_AtomicLock(&spurs_lock);
    if (!spurs) {
        CellSpursAttribute attr;
        CellSpurs *created = (CellSpurs *)memalign(CELL_SPURS_ALIGN, sizeof(CellSpurs));
        int ret;

        if (!created) {
            SDL_AtomicUnlock(&spurs_lock);
            SDL_OutOfMemory();
            return NULL;
        }
        /* The SPUs stay with the instance while it exists, rather than
           being given up and taken back between pieces of work, which costs
           PPU time each time */
        ret = cellSpursAttributeInitialize(&attr, PS3_SPURS_SPUS, PS3_SPURS_SPU_PRIORITY,
                                           PS3_SPURS_PPU_PRIORITY, false);
        if (ret == CELL_OK) {
            ret = cellSpursAttributeSetNamePrefix(&attr, "SDL", 3);
        }
        if (ret == CELL_OK) {
            ret = cellSpursInitializeWithAttribute(created, &attr);
        }
        if (ret != CELL_OK) {
            free(created);
            SDL_AtomicUnlock(&spurs_lock);
            SDL_SetError("cellSpursInitialize() failed: 0x%.8x", (unsigned int)ret);
            return NULL;
        }
        spurs = created;
    }
    ++spurs_refcount;
    result = spurs;
    SDL_AtomicUnlock(&spurs_lock);
    return result;
}

void SDL_PS3ReleaseSPURS(void)
{
    SDL_AtomicLock(&spurs_lock);
    if (spurs_refcount > 0 && --spurs_refcount == 0) {
        cellSpursFinalize(spurs);
        free(spurs);
        spurs = NULL;
    }
    SDL_AtomicUnlock(&spurs_lock);
}

#endif /* __PS3__ */

/* vi: set ts=4 sw=4 expandtab: */
