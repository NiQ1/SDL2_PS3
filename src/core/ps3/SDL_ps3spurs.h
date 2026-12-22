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

#ifndef SDL_ps3spurs_h_
#define SDL_ps3spurs_h_

/* SPURS helpers for SDL's SPU code */

#include <cell/spurs.h>

/* SPUs can't reach PPU thread stacks, which lv2 keeps in a segment of their
   own, so SPU programs can't be given buffers there */
extern SDL_bool PS3_SPUCanAccess(const void *p, size_t len);

/* One pause while waiting for an SPU job that was sent at 'start' (the
   time base, __mftb()). Most jobs take a few tens of microseconds, less
   than sleeping and being woken up does, so the first 50 microseconds
   spin, leaving the issue slots to the PPU's other hardware thread. After
   that the thread sleeps between looks, so other threads get the PPU
   however long the SPUs take (when a game's own SPU work keeps them, say). */
extern void PS3_PauseForSPU(Uint64 start);

/* SDL's SPURS instances, set up by the hints: audio's (which
   SDL_PS3AcquireSPURS() gives too) and the render driver's, which are
   separate or the same one. The number of SPUs the instance has is put in
   spus. */
typedef enum
{
    PS3_SPURS_AUDIO,
    PS3_SPURS_RENDER,
    PS3_SPURS_NUM_USERS
} PS3_SPURSUser;

extern CellSpurs *PS3_AcquireSPURS(PS3_SPURSUser user, int *spus);
extern void PS3_ReleaseSPURS(PS3_SPURSUser user);
extern SDL_bool PS3_IsSPURSShared(void); /* while any instance exists */

/* A SPURS instance holding spus SPUs for as long as it exists */
extern CellSpurs *PS3_CreateSPURS(int spus, int spu_priority, const char *name_prefix);
extern void PS3_DestroySPURS(CellSpurs *spurs);

/* Tasks running one SPU program, which stay loaded and wait for signals
   between pieces of work. The program is a SPURS task with a stack of
   stack_size bytes at the top of the local store; what's kept when a task is
   switched out is its writable data and its stack, so anything else must not
   need to outlive a piece of work. */
typedef struct PS3_SPURSTasks PS3_SPURSTasks;

/* Creates up to count tasks, task i with argument args[i]. Returns NULL if
   none could be created; check PS3_GetSPURSTaskCount() for how many were. */
extern PS3_SPURSTasks *PS3_CreateSPURSTasks(CellSpurs *spurs, const char *name, Uint8 priority,
                                            const void *elf, Uint32 stack_size,
                                            int count, const CellSpursTaskArgument *args);
extern int PS3_GetSPURSTaskCount(const PS3_SPURSTasks *tasks);
extern SDL_bool PS3_SignalSPURSTask(PS3_SPURSTasks *tasks, int index);

/* Signals each task once more, which must make it end, and waits up to
   timeout ms for them to. If they don't, their memory is left alone, as they
   may still run, and SDL_FALSE is returned: the memory they use must then be
   left alone too. */
extern SDL_bool PS3_DestroySPURSTasks(PS3_SPURSTasks *tasks, Uint32 timeout);

#endif /* SDL_ps3spurs_h_ */

/* vi: set ts=4 sw=4 expandtab: */
