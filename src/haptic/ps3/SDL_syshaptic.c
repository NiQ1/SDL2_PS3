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

#ifdef SDL_HAPTIC_PS3

/* Haptic devices on the PS3: the controllers' rumble motors, through
   libpad's cellPadSetActDirect(), like the Xbox 360's. Each connected pad
   with motors is one, in pad port order, with one left/right effect;
   SDL_HapticRumblePlay() works through it. The large motor takes the large
   magnitude, scaled like the joystick driver's rumble (see
   PS3_JoystickLargeMotorSpeed); the small motor is either on or off, and
   runs for any small magnitude. libpad has no effect length, so a thread stops
   the motors when it's over.

   libpad is the joystick driver's, so the haptic subsystem starts the
   joystick subsystem while it runs (games may start haptic alone, as
   SDL's testhaptic does). */

#include "SDL.h"
#include "SDL_events.h"
#include "SDL_haptic.h"
#include "SDL_timer.h"
#include "../SDL_syshaptic.h"
#include "../../joystick/SDL_sysjoystick.h"
#include "../../joystick/SDL_joystick_c.h"
#include "../../thread/SDL_systhread.h"

#include <cell/pad.h>

#define PS3_HAPTIC_NAME "PS3 Controller"

struct haptic_hwdata
{
    int port;
    SDL_mutex *mutex;
    SDL_Thread *thread;
    SDL_atomic_t stop_thread;
    Uint32 stop_ticks; /* when the effect ends: 0 when it isn't playing */
};

extern SDL_JoystickDriver SDL_PS3_JoystickDriver;
extern int PS3_JoystickGetPort(SDL_Joystick *joystick);
extern Uint8 PS3_JoystickLargeMotorSpeed(Uint16 strength);

static SDL_bool haptic_started_joysticks = SDL_FALSE;

/* The pad port of each device index: connected pads with motors, in port
   order, as the joystick driver counts them */
static int PS3_HapticPort(int index)
{
    CellPadInfo2 info;
    int i;

    if (cellPadGetInfo2(&info) != CELL_PAD_OK) {
        return -1;
    }
    for (i = 0; i < CELL_PAD_MAX_PORT_NUM; ++i) {
        if ((info.port_status[i] & CELL_PAD_STATUS_CONNECTED) &&
            (info.device_capability[i] & CELL_PAD_CAPABILITY_ACTUATOR)) {
            if (index == 0) {
                return i;
            }
            --index;
        }
    }
    return -1;
}

static void PS3_HapticSetMotors(int port, Uint16 large, Uint16 small)
{
    CellPadActParam param;

    SDL_zero(param);
    param.motor[0] = small ? 1 : 0;
    param.motor[1] = PS3_JoystickLargeMotorSpeed(large);
    cellPadSetActDirect((uint32_t)port, &param);
}

static int SDLCALL PS3_HapticThread(void *arg)
{
    struct haptic_hwdata *hwdata = (struct haptic_hwdata *)arg;

    while (!SDL_AtomicGet(&hwdata->stop_thread)) {
        SDL_Delay(10);
        SDL_LockMutex(hwdata->mutex);
        if (hwdata->stop_ticks && hwdata->stop_ticks != SDL_HAPTIC_INFINITY &&
            SDL_TICKS_PASSED(SDL_GetTicks(), hwdata->stop_ticks)) {
            hwdata->stop_ticks = 0;
            PS3_HapticSetMotors(hwdata->port, 0, 0);
        }
        SDL_UnlockMutex(hwdata->mutex);
    }
    return 0;
}

int SDL_SYS_HapticInit(void)
{
    if (SDL_InitSubSystem(SDL_INIT_JOYSTICK) < 0) {
        return -1;
    }
    haptic_started_joysticks = SDL_TRUE;
    return SDL_SYS_NumHaptics();
}

int SDL_SYS_NumHaptics(void)
{
    int count = 0;

    while (PS3_HapticPort(count) >= 0) {
        ++count;
    }
    return count;
}

const char *SDL_SYS_HapticName(int index)
{
    return (PS3_HapticPort(index) >= 0) ? PS3_HAPTIC_NAME : NULL;
}

static int PS3_HapticOpenPort(SDL_Haptic *haptic, int port)
{
    char name[32];

    haptic->supported = SDL_HAPTIC_LEFTRIGHT;
    haptic->neffects = 1;
    haptic->nplaying = 1;
    haptic->effects = (struct haptic_effect *)SDL_calloc(haptic->neffects, sizeof(struct haptic_effect));
    haptic->hwdata = (struct haptic_hwdata *)SDL_calloc(1, sizeof(*haptic->hwdata));
    if (!haptic->effects || !haptic->hwdata) {
        SDL_free(haptic->effects);
        SDL_free(haptic->hwdata);
        haptic->effects = NULL;
        haptic->hwdata = NULL;
        return SDL_OutOfMemory();
    }
    haptic->hwdata->port = port;
    haptic->hwdata->mutex = SDL_CreateMutex();
    if (haptic->hwdata->mutex) {
        (void)SDL_snprintf(name, sizeof(name), "SDLPS3Haptic%d", port);
        haptic->hwdata->thread = SDL_CreateThreadInternal(PS3_HapticThread, name, 16 * 1024, haptic->hwdata);
    }
    if (!haptic->hwdata->thread) {
        if (haptic->hwdata->mutex) {
            SDL_DestroyMutex(haptic->hwdata->mutex);
        }
        SDL_free(haptic->effects);
        SDL_free(haptic->hwdata);
        haptic->effects = NULL;
        haptic->hwdata = NULL;
        return -1;
    }
    PS3_HapticSetMotors(port, 0, 0);
    return 0;
}

int SDL_SYS_HapticOpen(SDL_Haptic *haptic)
{
    const int port = PS3_HapticPort(haptic->index);

    if (port < 0) {
        return SDL_SetError("Haptic: controller %d isn't connected", haptic->index);
    }
    return PS3_HapticOpenPort(haptic, port);
}

int SDL_SYS_HapticMouse(void)
{
    return -1;
}

int SDL_SYS_JoystickIsHaptic(SDL_Joystick *joystick)
{
    CellPadInfo2 info;
    int port;

    if (joystick->driver != &SDL_PS3_JoystickDriver) {
        return 0;
    }
    port = PS3_JoystickGetPort(joystick);
    if (port < 0 || port >= CELL_PAD_MAX_PORT_NUM || cellPadGetInfo2(&info) != CELL_PAD_OK) {
        return 0;
    }
    return (info.device_capability[port] & CELL_PAD_CAPABILITY_ACTUATOR) ? 1 : 0;
}

int SDL_SYS_HapticOpenFromJoystick(SDL_Haptic *haptic, SDL_Joystick *joystick)
{
    const int port = PS3_JoystickGetPort(joystick);
    int index;

    if (port < 0) {
        return SDL_SetError("Haptic: joystick has no pad port");
    }
    for (index = 0; PS3_HapticPort(index) >= 0; ++index) {
        if (PS3_HapticPort(index) == port) {
            haptic->index = (Uint8)index;
            break;
        }
    }
    return PS3_HapticOpenPort(haptic, port);
}

int SDL_SYS_JoystickSameHaptic(SDL_Haptic *haptic, SDL_Joystick *joystick)
{
    return (joystick->driver == &SDL_PS3_JoystickDriver &&
            PS3_JoystickGetPort(joystick) == haptic->hwdata->port) ? 1 : 0;
}

void SDL_SYS_HapticClose(SDL_Haptic *haptic)
{
    if (haptic->hwdata) {
        SDL_AtomicSet(&haptic->hwdata->stop_thread, 1);
        SDL_WaitThread(haptic->hwdata->thread, NULL);
        SDL_DestroyMutex(haptic->hwdata->mutex);
        PS3_HapticSetMotors(haptic->hwdata->port, 0, 0);
        SDL_free(haptic->hwdata);
        haptic->hwdata = NULL;
    }
    SDL_free(haptic->effects);
    haptic->effects = NULL;
    haptic->neffects = 0;
}

void SDL_SYS_HapticQuit(void)
{
    /* SDL_Quit() may have shut the joysticks down already, whatever the
       count says; quitting them again would quit events once too often */
    if (haptic_started_joysticks) {
        haptic_started_joysticks = SDL_FALSE;
        if (SDL_JoysticksInitialized()) {
            SDL_QuitSubSystem(SDL_INIT_JOYSTICK);
        }
    }
}

int SDL_SYS_HapticNewEffect(SDL_Haptic *haptic, struct haptic_effect *effect, SDL_HapticEffect *base)
{
    if (base->type != SDL_HAPTIC_LEFTRIGHT) {
        return SDL_SetError("Haptic: the PS3 controller only has left/right effects");
    }
    return SDL_SYS_HapticUpdateEffect(haptic, effect, base);
}

int SDL_SYS_HapticUpdateEffect(SDL_Haptic *haptic, struct haptic_effect *effect, SDL_HapticEffect *data)
{
    if (data->type != SDL_HAPTIC_LEFTRIGHT) {
        return SDL_SetError("Haptic: the PS3 controller only has left/right effects");
    }
    /* A playing effect changes strength right away */
    SDL_LockMutex(haptic->hwdata->mutex);
    if (haptic->hwdata->stop_ticks) {
        PS3_HapticSetMotors(haptic->hwdata->port, data->leftright.large_magnitude, data->leftright.small_magnitude);
    }
    SDL_UnlockMutex(haptic->hwdata->mutex);
    return 0;
}

int SDL_SYS_HapticRunEffect(SDL_Haptic *haptic, struct haptic_effect *effect, Uint32 iterations)
{
    const SDL_HapticLeftRight *leftright = &effect->effect.leftright;

    SDL_LockMutex(haptic->hwdata->mutex);
    if (leftright->length == SDL_HAPTIC_INFINITY || iterations == SDL_HAPTIC_INFINITY) {
        haptic->hwdata->stop_ticks = SDL_HAPTIC_INFINITY;
    } else {
        haptic->hwdata->stop_ticks = SDL_GetTicks() + leftright->length * iterations;
        if (haptic->hwdata->stop_ticks == 0 || haptic->hwdata->stop_ticks == SDL_HAPTIC_INFINITY) {
            haptic->hwdata->stop_ticks = 1;
        }
    }
    PS3_HapticSetMotors(haptic->hwdata->port, leftright->large_magnitude, leftright->small_magnitude);
    SDL_UnlockMutex(haptic->hwdata->mutex);
    return 0;
}

int SDL_SYS_HapticStopEffect(SDL_Haptic *haptic, struct haptic_effect *effect)
{
    SDL_LockMutex(haptic->hwdata->mutex);
    haptic->hwdata->stop_ticks = 0;
    PS3_HapticSetMotors(haptic->hwdata->port, 0, 0);
    SDL_UnlockMutex(haptic->hwdata->mutex);
    return 0;
}

void SDL_SYS_HapticDestroyEffect(SDL_Haptic *haptic, struct haptic_effect *effect)
{
    SDL_SYS_HapticStopEffect(haptic, effect);
}

int SDL_SYS_HapticGetEffectStatus(SDL_Haptic *haptic, struct haptic_effect *effect)
{
    return SDL_Unsupported();
}

int SDL_SYS_HapticSetGain(SDL_Haptic *haptic, int gain)
{
    return SDL_Unsupported();
}

int SDL_SYS_HapticSetAutocenter(SDL_Haptic *haptic, int autocenter)
{
    return SDL_Unsupported();
}

int SDL_SYS_HapticPause(SDL_Haptic *haptic)
{
    return SDL_Unsupported();
}

int SDL_SYS_HapticUnpause(SDL_Haptic *haptic)
{
    return SDL_Unsupported();
}

int SDL_SYS_HapticStopAll(SDL_Haptic *haptic)
{
    return SDL_SYS_HapticStopEffect(haptic, NULL);
}

#endif /* SDL_HAPTIC_PS3 */

/* vi: set ts=4 sw=4 expandtab: */
