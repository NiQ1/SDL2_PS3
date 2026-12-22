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

/* SDL's SPURS instances. SDL's SPU work runs in them as SPURS tasks: audio
   mixing and resampling, and the render driver's texture copies. Other
   libraries can add their workloads to the audio one, such as SDL_mixer's
   firmware MP3 decoder, so that they share its SPUs instead of each holding
   SPUs of their own. By default audio and rendering have separate
   instances, so that neither waits for the other; with
   SDL_HINT_PS3_SPURS_SHARED they share one, which holds fewer SPUs in all.
   Each is created when first asked for and finalized when the last user
   lets go.

   Also helpers for SPURS instances and tasks, see SDL_ps3spurs.h. */

#include "SDL_system.h"
#include "SDL_atomic.h"
#include "SDL_endian.h"
#include "SDL_error.h"
#include "SDL_hints.h"
#include "SDL_timer.h"
#include "SDL_ps3spurs.h"

#include <stdlib.h>
#include <ppu_intrinsics.h>
#include <sys/sys_time.h>
#include <sys/timer.h>

#define PS3_SPURS_SHARED_SPUS  2    /* default SPUs of the shared instance */
#define PS3_SPURS_AUDIO_SPUS   2    /* default SPUs of the audio instance */
#define PS3_SPURS_RENDER_SPUS  2    /* default SPUs of the render instance */
#define PS3_SPURS_MAX_SPUS     6
#define PS3_SPURS_SPU_PRIORITY 100  /* of its SPU thread group */
#define PS3_SPURS_PPU_PRIORITY 1000 /* of the handler threads */
#define PS3_SPURS_MAX_TASKS    6
#define PS3_STACK_SEGMENT      0xD  /* where lv2 puts PPU thread stacks */
#define PS3_LS_SIZE            0x40000
#define PS3_SPIN_US            50   /* waits for SPU jobs spin this long, then sleep */
#define PS3_SLEEP_US           30   /* between looks after that */

struct PS3_SPURSTasks
{
    CellSpursTaskset2 *taskset;
    CellSpursTaskId ids[PS3_SPURS_MAX_TASKS];
    void *contexts[PS3_SPURS_MAX_TASKS];
    int count;
};

static SDL_SpinLock spurs_lock;
static SDL_bool spurs_shared;        /* how the instances were set up */
static CellSpurs *spurs[PS3_SPURS_NUM_USERS];
static int spurs_spus[PS3_SPURS_NUM_USERS];
static int spurs_refcount[PS3_SPURS_NUM_USERS];

void PS3_PauseForSPU(Uint64 start)
{
    static Uint64 spin_ticks;

    if (!spin_ticks) {
        spin_ticks = sys_time_get_timebase_frequency() * PS3_SPIN_US / 1000000;
    }
    if (__mftb() - start < spin_ticks) {
        __db16cyc();
    } else {
        sys_timer_usleep(PS3_SLEEP_US);
    }
}

SDL_bool PS3_SPUCanAccess(const void *p, size_t len)
{
    const Uint64 start = (Uint64)(uintptr_t)p;

    return (start >> 28) != PS3_STACK_SEGMENT && ((start + len - 1) >> 28) != PS3_STACK_SEGMENT;
}

CellSpurs *PS3_CreateSPURS(int spus, int spu_priority, const char *name_prefix)
{
    CellSpurs *created = (CellSpurs *)memalign(CELL_SPURS_ALIGN, sizeof(CellSpurs));
    CellSpursAttribute attr;
    int ret;

    if (!created) {
        SDL_OutOfMemory();
        return NULL;
    }
    /* The SPUs stay with the instance while it exists, rather than being
       given up and taken back between pieces of work, which costs PPU time
       each time */
    ret = cellSpursAttributeInitialize(&attr, spus, spu_priority, PS3_SPURS_PPU_PRIORITY, false);
    if (ret == CELL_OK) {
        ret = cellSpursAttributeSetNamePrefix(&attr, name_prefix, SDL_strlen(name_prefix));
    }
    if (ret == CELL_OK) {
        ret = cellSpursInitializeWithAttribute(created, &attr);
    }
    if (ret != CELL_OK) {
        free(created);
        SDL_SetError("cellSpursInitialize() failed: 0x%.8x", (unsigned int)ret);
        return NULL;
    }
    return created;
}

void PS3_DestroySPURS(CellSpurs *instance)
{
    if (instance) {
        cellSpursFinalize(instance);
        free(instance);
    }
}

/* The SPUs an instance gets, from a hint or the default */
static int PS3_GetSPUsHint(const char *name, int default_value)
{
    const char *hint = SDL_GetHint(name);
    const int spus = (hint && *hint) ? SDL_atoi(hint) : default_value;

    return SDL_clamp(spus, 1, PS3_SPURS_MAX_SPUS);
}

CellSpurs *PS3_AcquireSPURS(PS3_SPURSUser user, int *spus)
{
    CellSpurs *result;
    int slot;

    SDL_AtomicLock(&spurs_lock);
    if (!spurs[0] && !spurs[1]) {
        /* Nothing set up yet, so the hints decide how */
        spurs_shared = SDL_GetHintBoolean(SDL_HINT_PS3_SPURS_SHARED, SDL_FALSE);
    }
    slot = spurs_shared ? 0 : (int)user;
    if (!spurs[slot]) {
        int count;

        if (spurs_shared) {
            count = PS3_GetSPUsHint(SDL_HINT_PS3_SPURS_SPUS, PS3_SPURS_SHARED_SPUS);
        } else if (user == PS3_SPURS_AUDIO) {
            count = PS3_GetSPUsHint(SDL_HINT_PS3_AUDIO_SPUS, PS3_SPURS_AUDIO_SPUS);
        } else {
            count = PS3_GetSPUsHint(SDL_HINT_PS3_RENDER_SPUS, PS3_SPURS_RENDER_SPUS);
        }
        spurs[slot] = PS3_CreateSPURS(count, PS3_SPURS_SPU_PRIORITY,
                                      spurs_shared ? "SDL" : (user == PS3_SPURS_AUDIO) ? "SDLaudio" : "SDLrender");
        spurs_spus[slot] = count;
    }
    if (spurs[slot]) {
        ++spurs_refcount[slot];
    }
    result = spurs[slot];
    if (spus) {
        *spus = spurs_spus[slot];
    }
    SDL_AtomicUnlock(&spurs_lock);
    return result;
}

void PS3_ReleaseSPURS(PS3_SPURSUser user)
{
    int slot;

    SDL_AtomicLock(&spurs_lock);
    slot = spurs_shared ? 0 : (int)user;
    if (spurs_refcount[slot] > 0 && --spurs_refcount[slot] == 0) {
        PS3_DestroySPURS(spurs[slot]);
        spurs[slot] = NULL;
    }
    SDL_AtomicUnlock(&spurs_lock);
}

SDL_bool PS3_IsSPURSShared(void)
{
    return spurs_shared;
}

struct CellSpurs *SDL_PS3AcquireSPURS(void)
{
    return PS3_AcquireSPURS(PS3_SPURS_AUDIO, NULL);
}

void SDL_PS3ReleaseSPURS(void)
{
    PS3_ReleaseSPURS(PS3_SPURS_AUDIO);
}

/* The LS blocks to keep when a task is switched out: its writable segments
   (the code can be loaded again from the ELF) and its stack */
static SDL_bool PS3_GetSaveLsPattern(const Uint8 *elf, Uint32 stack_size, CellSpursTaskLsPattern *pattern)
{
    const Uint32 phoff = SDL_SwapBE32(*(const Uint32 *)(elf + 28));
    const Uint16 phentsize = SDL_SwapBE16(*(const Uint16 *)(elf + 42));
    const Uint16 phnum = SDL_SwapBE16(*(const Uint16 *)(elf + 44));
    CellSpursTaskLsPattern part;
    Uint16 i;

    if (cellSpursTaskGenerateLsPattern(pattern, PS3_LS_SIZE - stack_size, stack_size) != CELL_OK) {
        return SDL_FALSE;
    }
    for (i = 0; i < phnum; ++i) {
        const Uint8 *ph = elf + phoff + (Uint32)i * phentsize;
        const Uint32 type = SDL_SwapBE32(*(const Uint32 *)(ph + 0));
        const Uint32 vaddr = SDL_SwapBE32(*(const Uint32 *)(ph + 8));
        const Uint32 memsz = SDL_SwapBE32(*(const Uint32 *)(ph + 20));
        const Uint32 flags = SDL_SwapBE32(*(const Uint32 *)(ph + 24));
        Uint32 start, end;

        if (type != 1 /* PT_LOAD */ || !(flags & 2 /* PF_W */) || memsz == 0) {
            continue;
        }
        start = vaddr & ~2047U;
        end = (vaddr + memsz + 2047) & ~2047U;
        if (cellSpursTaskGenerateLsPattern(&part, start, end - start) != CELL_OK) {
            return SDL_FALSE;
        }
        pattern->u64[0] |= part.u64[0];
        pattern->u64[1] |= part.u64[1];
    }
    return SDL_TRUE;
}

static void PS3_FreeSPURSTasks(PS3_SPURSTasks *tasks)
{
    int i;

    if (tasks->taskset) {
        cellSpursDestroyTaskset2(tasks->taskset);
        free(tasks->taskset);
    }
    for (i = 0; i < PS3_SPURS_MAX_TASKS; ++i) {
        free(tasks->contexts[i]);
    }
    SDL_free(tasks);
}

PS3_SPURSTasks *PS3_CreateSPURSTasks(CellSpurs *instance, const char *name, Uint8 priority,
                                     const void *elf, Uint32 stack_size,
                                     int count, const CellSpursTaskArgument *args)
{
    PS3_SPURSTasks *tasks = (PS3_SPURSTasks *)SDL_calloc(1, sizeof(PS3_SPURSTasks));
    CellSpursTasksetAttribute2 taskset_attr;
    CellSpursTaskAttribute2 task_attr;
    Uint32 context_size;

    if (!tasks) {
        SDL_OutOfMemory();
        return NULL;
    }
    count = SDL_min(count, PS3_SPURS_MAX_TASKS);

    tasks->taskset = (CellSpursTaskset2 *)memalign(CELL_SPURS_TASKSET2_ALIGN, sizeof(CellSpursTaskset2));
    if (!tasks->taskset) {
        PS3_FreeSPURSTasks(tasks);
        SDL_OutOfMemory();
        return NULL;
    }
    cellSpursTasksetAttribute2Initialize(&taskset_attr);
    taskset_attr.name = name;
    SDL_memset(taskset_attr.priority, priority, sizeof(taskset_attr.priority));
    taskset_attr.maxContention = (unsigned int)count;
    if (cellSpursCreateTaskset2(instance, tasks->taskset, &taskset_attr) != CELL_OK) {
        free(tasks->taskset);
        tasks->taskset = NULL;
        PS3_FreeSPURSTasks(tasks);
        SDL_SetError("cellSpursCreateTaskset2() failed");
        return NULL;
    }

    cellSpursTaskAttribute2Initialize(&task_attr);
    if (!PS3_GetSaveLsPattern((const Uint8 *)elf, stack_size, &task_attr.lsPattern) ||
        cellSpursTaskGetContextSaveAreaSize(&context_size, &task_attr.lsPattern) != CELL_OK) {
        PS3_FreeSPURSTasks(tasks);
        SDL_SetError("Couldn't work out the SPU task's context");
        return NULL;
    }
    task_attr.sizeContext = context_size;
    task_attr.name = name;
    while (tasks->count < count) {
        void *context = memalign(CELL_SPURS_TASK_CONTEXT_ALIGN, context_size);

        if (!context) {
            break;
        }
        task_attr.eaContext = (Uint64)(uintptr_t)context;
        if (cellSpursCreateTask2(tasks->taskset, &tasks->ids[tasks->count], elf,
                                 &args[tasks->count], &task_attr) != CELL_OK) {
            free(context);
            break;
        }
        tasks->contexts[tasks->count++] = context;
    }
    if (tasks->count == 0) {
        PS3_FreeSPURSTasks(tasks);
        SDL_SetError("cellSpursCreateTask2() failed");
        return NULL;
    }
    return tasks;
}

int PS3_GetSPURSTaskCount(const PS3_SPURSTasks *tasks)
{
    return tasks->count;
}

SDL_bool PS3_SignalSPURSTask(PS3_SPURSTasks *tasks, int index)
{
    return cellSpursSendSignal((CellSpursTaskset *)tasks->taskset, tasks->ids[index]) == CELL_OK;
}

SDL_bool PS3_DestroySPURSTasks(PS3_SPURSTasks *tasks, Uint32 timeout)
{
    const Uint64 start = SDL_GetTicks64();
    int i;

    for (i = 0; i < tasks->count; ++i) {
        PS3_SignalSPURSTask(tasks, i);
    }
    for (i = 0; i < tasks->count; ++i) {
        int exit_code;

        while (cellSpursTryJoinTask2(tasks->taskset, tasks->ids[i], &exit_code) != CELL_OK) {
            if (SDL_GetTicks64() - start > timeout) {
                return SDL_FALSE; /* it never ran; leave it rather than wait forever */
            }
            SDL_Delay(1);
        }
    }
    PS3_FreeSPURSTasks(tasks);
    return SDL_TRUE;
}

#endif /* __PS3__ */

/* vi: set ts=4 sw=4 expandtab: */
