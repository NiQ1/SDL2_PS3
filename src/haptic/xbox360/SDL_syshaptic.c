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

#ifdef SDL_HAPTIC_XBOX360

/* Haptic devices on the Xbox 360: the controllers' rumble motors, through
   XInputSetState(), like SDL's XInput haptic devices on Windows. Each
   connected controller is one, in the order of the joysticks, with one
   left/right effect; SDL_HapticRumblePlay() works through it. XInput has
   no effect length, so a thread stops the motors when it's over. */

#include "SDL_events.h"
#include "SDL_haptic.h"
#include "SDL_timer.h"
#include "../SDL_syshaptic.h"
#include "../../joystick/SDL_sysjoystick.h"
#include "../../core/windows/SDL_windows.h"
#include "../../thread/SDL_systhread.h"

struct haptic_hwdata
{
    DWORD userid;
    SDL_mutex *mutex;
    SDL_Thread *thread;
    SDL_atomic_t stop_thread;
    Uint32 stop_ticks; /* when the effect ends: 0 when it isn't playing */
};

extern SDL_JoystickDriver SDL_XBOX360_JoystickDriver;

/* The controller slot of each device index, as the joystick driver counts */
static int XBOX360_HapticSlot(int index)
{
    DWORD i;

    for (i = 0; i < XUSER_MAX_COUNT; ++i) {
        XINPUT_CAPABILITIES caps;

        if (XInputGetCapabilities(i, XINPUT_FLAG_GAMEPAD, &caps) == ERROR_SUCCESS) {
            if (index == 0) {
                return (int)i;
            }
            --index;
        }
    }
    return -1;
}

static void XBOX360_HapticSetMotors(DWORD userid, Uint16 left, Uint16 right)
{
    XINPUT_VIBRATION vibration;

    vibration.wLeftMotorSpeed = left;
    vibration.wRightMotorSpeed = right;
    XInputSetState(userid, &vibration);
}

static int SDLCALL XBOX360_HapticThread(void *arg)
{
    struct haptic_hwdata *hwdata = (struct haptic_hwdata *)arg;

    while (!SDL_AtomicGet(&hwdata->stop_thread)) {
        SDL_Delay(10);
        SDL_LockMutex(hwdata->mutex);
        if (hwdata->stop_ticks && hwdata->stop_ticks != SDL_HAPTIC_INFINITY &&
            SDL_TICKS_PASSED(SDL_GetTicks(), hwdata->stop_ticks)) {
            hwdata->stop_ticks = 0;
            XBOX360_HapticSetMotors(hwdata->userid, 0, 0);
        }
        SDL_UnlockMutex(hwdata->mutex);
    }
    return 0;
}

int SDL_SYS_HapticInit(void)
{
    return SDL_SYS_NumHaptics();
}

int SDL_SYS_NumHaptics(void)
{
    int count = 0;

    while (XBOX360_HapticSlot(count) >= 0) {
        ++count;
    }
    return count;
}

const char *SDL_SYS_HapticName(int index)
{
    return (XBOX360_HapticSlot(index) >= 0) ? "Xbox 360 Controller" : NULL;
}

static int XBOX360_HapticOpenSlot(SDL_Haptic *haptic, int slot)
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
    haptic->hwdata->userid = (DWORD)slot;
    haptic->hwdata->mutex = SDL_CreateMutex();
    if (haptic->hwdata->mutex) {
        (void)SDL_snprintf(name, sizeof(name), "SDLXbox360Haptic%d", slot);
        haptic->hwdata->thread = SDL_CreateThreadInternal(XBOX360_HapticThread, name, 16 * 1024, haptic->hwdata);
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
    XBOX360_HapticSetMotors(haptic->hwdata->userid, 0, 0);
    return 0;
}

int SDL_SYS_HapticOpen(SDL_Haptic *haptic)
{
    const int slot = XBOX360_HapticSlot(haptic->index);

    if (slot < 0) {
        return SDL_SetError("Haptic: controller %d isn't connected", haptic->index);
    }
    return XBOX360_HapticOpenSlot(haptic, slot);
}

int SDL_SYS_HapticMouse(void)
{
    return -1;
}

int SDL_SYS_JoystickIsHaptic(SDL_Joystick *joystick)
{
    return (joystick->driver == &SDL_XBOX360_JoystickDriver) ? 1 : 0;
}

int SDL_SYS_HapticOpenFromJoystick(SDL_Haptic *haptic, SDL_Joystick *joystick)
{
    /* The joystick's player index is its controller slot */
    const int slot = SDL_JoystickGetPlayerIndex(joystick);
    int index;

    if (slot < 0) {
        return SDL_SetError("Haptic: joystick has no controller slot");
    }
    for (index = 0; XBOX360_HapticSlot(index) >= 0; ++index) {
        if (XBOX360_HapticSlot(index) == slot) {
            haptic->index = (Uint8)index;
            break;
        }
    }
    return XBOX360_HapticOpenSlot(haptic, slot);
}

int SDL_SYS_JoystickSameHaptic(SDL_Haptic *haptic, SDL_Joystick *joystick)
{
    return (SDL_SYS_JoystickIsHaptic(joystick) &&
            (DWORD)SDL_JoystickGetPlayerIndex(joystick) == haptic->hwdata->userid) ? 1 : 0;
}

void SDL_SYS_HapticClose(SDL_Haptic *haptic)
{
    if (haptic->hwdata) {
        SDL_AtomicSet(&haptic->hwdata->stop_thread, 1);
        SDL_WaitThread(haptic->hwdata->thread, NULL);
        SDL_DestroyMutex(haptic->hwdata->mutex);
        XBOX360_HapticSetMotors(haptic->hwdata->userid, 0, 0);
        SDL_free(haptic->hwdata);
        haptic->hwdata = NULL;
    }
    SDL_free(haptic->effects);
    haptic->effects = NULL;
    haptic->neffects = 0;
}

void SDL_SYS_HapticQuit(void)
{
}

int SDL_SYS_HapticNewEffect(SDL_Haptic *haptic, struct haptic_effect *effect, SDL_HapticEffect *base)
{
    if (base->type != SDL_HAPTIC_LEFTRIGHT) {
        return SDL_SetError("Haptic: the Xbox 360 controller only has left/right effects");
    }
    return SDL_SYS_HapticUpdateEffect(haptic, effect, base);
}

int SDL_SYS_HapticUpdateEffect(SDL_Haptic *haptic, struct haptic_effect *effect, SDL_HapticEffect *data)
{
    if (data->type != SDL_HAPTIC_LEFTRIGHT) {
        return SDL_SetError("Haptic: the Xbox 360 controller only has left/right effects");
    }
    /* A playing effect changes strength right away */
    SDL_LockMutex(haptic->hwdata->mutex);
    if (haptic->hwdata->stop_ticks) {
        XBOX360_HapticSetMotors(haptic->hwdata->userid, data->leftright.large_magnitude, data->leftright.small_magnitude);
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
    XBOX360_HapticSetMotors(haptic->hwdata->userid, leftright->large_magnitude, leftright->small_magnitude);
    SDL_UnlockMutex(haptic->hwdata->mutex);
    return 0;
}

int SDL_SYS_HapticStopEffect(SDL_Haptic *haptic, struct haptic_effect *effect)
{
    SDL_LockMutex(haptic->hwdata->mutex);
    haptic->hwdata->stop_ticks = 0;
    XBOX360_HapticSetMotors(haptic->hwdata->userid, 0, 0);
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

#endif /* SDL_HAPTIC_XBOX360 */

/* vi: set ts=4 sw=4 expandtab: */
