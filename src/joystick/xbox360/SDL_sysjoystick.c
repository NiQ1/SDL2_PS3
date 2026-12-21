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

#ifdef SDL_JOYSTICK_XBOX360

/* Xbox 360 controllers through XInput.

   Each of the four XInput user slots is a potential joystick. Slots are
   polled for (dis)connection in Detect(), and the axes, buttons and hat are
   reported in the same layout as SDL's Windows XInput driver, so code that
   uses the raw joystick API behaves the same on both platforms. The guide
   button is reserved by the system and isn't visible to titles.

   Wired controllers report SDL_JOYSTICK_POWER_WIRED. A wireless one's
   battery level comes from XamInputGetDeviceStats(), which the XDK has no
   header or documentation for: it's looked up by its number in xam.xex,
   and without it the level is unknown. */

#include "../../core/windows/SDL_windows.h"

#include "SDL_events.h"
#include "SDL_joystick.h"
#include "SDL_timer.h"
#include "../SDL_sysjoystick.h"
#include "../SDL_joystick_c.h"
#include "../usb_ids.h"

#define XBOX360_BATTERY_INTERVAL 5000 /* ms between battery level checks */
#define XBOX360_GET_DEVICE_STATS 407  /* XamInputGetDeviceStats()'s export number in xam.xex */

/* What XamInputGetDeviceStats() fills in (the names of its fields are in
   the XDK libraries' debug information); the rest is room in case a system
   version fills in more */
typedef struct XBOX360_DeviceStats
{
    DWORD battery_level; /* 0 (empty) to 3 (full) */
    DWORD battery_type;
    DWORD signal_strength;
    DWORD device_type;
    DWORD device_port;
    DWORD device_version;
    DWORD jumped;
    DWORD reserved[9];
} XBOX360_DeviceStats;

typedef DWORD(WINAPI *XBOX360_GetDeviceStatsFunc)(DWORD user_index, XBOX360_DeviceStats *stats);

typedef struct XBOX360_ControllerSlot
{
    SDL_bool connected;
    BYTE subtype;
    SDL_bool wireless;
    SDL_JoystickID instance_id;
} XBOX360_ControllerSlot;

struct joystick_hwdata
{
    DWORD userid;
    DWORD packet_number;
    SDL_bool have_state;
    SDL_bool wireless;
    Uint32 battery_checked; /* SDL_GetTicks() of the last battery level check */
};

static XBOX360_ControllerSlot XBOX360_slots[XUSER_MAX_COUNT];
static XBOX360_GetDeviceStatsFunc XBOX360_GetDeviceStats;

static const WORD XBOX360_buttons[] = {
    XINPUT_GAMEPAD_A, XINPUT_GAMEPAD_B, XINPUT_GAMEPAD_X, XINPUT_GAMEPAD_Y,
    XINPUT_GAMEPAD_LEFT_SHOULDER, XINPUT_GAMEPAD_RIGHT_SHOULDER, XINPUT_GAMEPAD_BACK, XINPUT_GAMEPAD_START,
    XINPUT_GAMEPAD_LEFT_THUMB, XINPUT_GAMEPAD_RIGHT_THUMB
};

static int XBOX360_SlotForDeviceIndex(int device_index)
{
    int i;
    for (i = 0; i < XUSER_MAX_COUNT; ++i) {
        if (XBOX360_slots[i].connected) {
            if (device_index == 0) {
                return i;
            }
            --device_index;
        }
    }
    return -1;
}

static const char *XBOX360_NameForSubtype(BYTE subtype)
{
    switch (subtype) {
    case XINPUT_DEVSUBTYPE_WHEEL:
        return "Xbox 360 Wheel";
    case XINPUT_DEVSUBTYPE_ARCADE_STICK:
        return "Xbox 360 Arcade Stick";
    case XINPUT_DEVSUBTYPE_FLIGHT_STICK:
        return "Xbox 360 Flight Stick";
    case XINPUT_DEVSUBTYPE_DANCEPAD:
        return "Xbox 360 Dance Pad";
    case XINPUT_DEVSUBTYPE_GUITAR:
    case XINPUT_DEVSUBTYPE_GUITAR_ALTERNATE:
    case XINPUT_DEVSUBTYPE_GUITAR_BASS:
        return "Xbox 360 Guitar";
    case XINPUT_DEVSUBTYPE_DRUM_KIT:
        return "Xbox 360 Drum Kit";
    case XINPUT_DEVSUBTYPE_ARCADE_PAD:
        return "Xbox 360 Arcade Pad";
    default:
        return "Xbox 360 Controller";
    }
}

static void XBOX360_JoystickDetect(void)
{
    DWORD i;

    for (i = 0; i < XUSER_MAX_COUNT; ++i) {
        XBOX360_ControllerSlot *slot = &XBOX360_slots[i];
        XINPUT_CAPABILITIES caps;
        SDL_bool connected;

        connected = (XInputGetCapabilities(i, XINPUT_FLAG_GAMEPAD, &caps) == ERROR_SUCCESS) ? SDL_TRUE : SDL_FALSE;
        if (connected && !slot->connected) {
            slot->connected = SDL_TRUE;
            slot->subtype = caps.SubType;
            slot->wireless = (caps.Flags & XINPUT_CAPS_WIRELESS) ? SDL_TRUE : SDL_FALSE;
            slot->instance_id = SDL_GetNextJoystickInstanceID();
            SDL_PrivateJoystickAdded(slot->instance_id);
        } else if (!connected && slot->connected) {
            slot->connected = SDL_FALSE;
            SDL_PrivateJoystickRemoved(slot->instance_id);
        }
    }
}

static int XBOX360_JoystickInit(void)
{
    const HMODULE xam = GetModuleHandleA("xam.xex");

    XBOX360_GetDeviceStats = xam ? (XBOX360_GetDeviceStatsFunc)GetProcAddress(xam, (LPCSTR)XBOX360_GET_DEVICE_STATS) : NULL;
    SDL_zeroa(XBOX360_slots);
    XBOX360_JoystickDetect();
    return 0;
}

static int XBOX360_JoystickGetCount(void)
{
    int i, count = 0;
    for (i = 0; i < XUSER_MAX_COUNT; ++i) {
        if (XBOX360_slots[i].connected) {
            ++count;
        }
    }
    return count;
}

static const char *XBOX360_JoystickGetDeviceName(int device_index)
{
    const int slot = XBOX360_SlotForDeviceIndex(device_index);
    if (slot < 0) {
        return NULL;
    }
    return XBOX360_NameForSubtype(XBOX360_slots[slot].subtype);
}

static const char *XBOX360_JoystickGetDevicePath(int device_index)
{
    return NULL;
}

static int XBOX360_JoystickGetDeviceSteamVirtualGamepadSlot(int device_index)
{
    return -1;
}

static int XBOX360_JoystickGetDevicePlayerIndex(int device_index)
{
    /* The XInput user slot is the player number shown on the ring of light */
    return XBOX360_SlotForDeviceIndex(device_index);
}

static void XBOX360_JoystickSetDevicePlayerIndex(int device_index, int player_index)
{
    /* The player index is fixed by the system */
}

static SDL_JoystickGUID XBOX360_JoystickGetDeviceGUID(int device_index)
{
    const int slot = XBOX360_SlotForDeviceIndex(device_index);
    const BYTE subtype = (slot >= 0) ? XBOX360_slots[slot].subtype : 0;

    return SDL_CreateJoystickGUID(SDL_HARDWARE_BUS_USB, USB_VENDOR_MICROSOFT, USB_PRODUCT_XBOX360_WIRED_CONTROLLER, 0,
                                  NULL, XBOX360_NameForSubtype(subtype), 0, subtype);
}

static SDL_JoystickID XBOX360_JoystickGetDeviceInstanceID(int device_index)
{
    const int slot = XBOX360_SlotForDeviceIndex(device_index);
    if (slot < 0) {
        return -1;
    }
    return XBOX360_slots[slot].instance_id;
}

static int XBOX360_JoystickOpen(SDL_Joystick *joystick, int device_index)
{
    const int slot = XBOX360_SlotForDeviceIndex(device_index);

    if (slot < 0) {
        return SDL_SetError("No joystick available with that index");
    }

    joystick->hwdata = (struct joystick_hwdata *)SDL_calloc(1, sizeof(*joystick->hwdata));
    if (!joystick->hwdata) {
        return SDL_OutOfMemory();
    }
    joystick->hwdata->userid = (DWORD)slot;

    joystick->naxes = 6;
    joystick->nbuttons = SDL_arraysize(XBOX360_buttons);
    joystick->nhats = 1;

    joystick->hwdata->wireless = XBOX360_slots[slot].wireless;
    joystick->epowerlevel = joystick->hwdata->wireless ? SDL_JOYSTICK_POWER_UNKNOWN : SDL_JOYSTICK_POWER_WIRED;

    return 0;
}

static int XBOX360_JoystickRumble(SDL_Joystick *joystick, Uint16 low_frequency_rumble, Uint16 high_frequency_rumble)
{
    XINPUT_VIBRATION vibration;

    vibration.wLeftMotorSpeed = low_frequency_rumble;
    vibration.wRightMotorSpeed = high_frequency_rumble;
    if (XInputSetState(joystick->hwdata->userid, &vibration) != ERROR_SUCCESS) {
        return SDL_SetError("XInputSetState() failed");
    }
    return 0;
}

static int XBOX360_JoystickRumbleTriggers(SDL_Joystick *joystick, Uint16 left_rumble, Uint16 right_rumble)
{
    return SDL_Unsupported();
}

static Uint32 XBOX360_JoystickGetCapabilities(SDL_Joystick *joystick)
{
    return SDL_JOYCAP_RUMBLE;
}

static int XBOX360_JoystickSetLED(SDL_Joystick *joystick, Uint8 red, Uint8 green, Uint8 blue)
{
    return SDL_Unsupported();
}

static int XBOX360_JoystickSendEffect(SDL_Joystick *joystick, const void *data, int size)
{
    return SDL_Unsupported();
}

static int XBOX360_JoystickSetSensorsEnabled(SDL_Joystick *joystick, SDL_bool enabled)
{
    return SDL_Unsupported();
}

static void XBOX360_UpdateBattery(SDL_Joystick *joystick)
{
    struct joystick_hwdata *hwdata = joystick->hwdata;
    XBOX360_DeviceStats stats;
    const Uint32 now = SDL_GetTicks();

    if (!hwdata->wireless || !XBOX360_GetDeviceStats ||
        (hwdata->battery_checked && !SDL_TICKS_PASSED(now, hwdata->battery_checked + XBOX360_BATTERY_INTERVAL))) {
        return;
    }
    hwdata->battery_checked = now ? now : 1;

    SDL_zero(stats);
    if (XBOX360_GetDeviceStats(hwdata->userid, &stats) != ERROR_SUCCESS) {
        return;
    }
    switch (stats.battery_level) {
    case 0:
        SDL_PrivateJoystickBatteryLevel(joystick, SDL_JOYSTICK_POWER_EMPTY);
        break;
    case 1:
        SDL_PrivateJoystickBatteryLevel(joystick, SDL_JOYSTICK_POWER_LOW);
        break;
    case 2:
        SDL_PrivateJoystickBatteryLevel(joystick, SDL_JOYSTICK_POWER_MEDIUM);
        break;
    case 3:
        SDL_PrivateJoystickBatteryLevel(joystick, SDL_JOYSTICK_POWER_FULL);
        break;
    default:
        break;
    }
}

static void XBOX360_JoystickUpdate(SDL_Joystick *joystick)
{
    XINPUT_STATE state;
    const XINPUT_GAMEPAD *pad = &state.Gamepad;
    Uint8 button;
    Uint8 hat = SDL_HAT_CENTERED;

    XBOX360_UpdateBattery(joystick);

    if (XInputGetState(joystick->hwdata->userid, &state) != ERROR_SUCCESS) {
        return; /* Detect() will report the removal */
    }
    if (joystick->hwdata->have_state && state.dwPacketNumber == joystick->hwdata->packet_number) {
        return; /* nothing changed */
    }
    joystick->hwdata->packet_number = state.dwPacketNumber;
    joystick->hwdata->have_state = SDL_TRUE;

    SDL_PrivateJoystickAxis(joystick, 0, pad->sThumbLX);
    SDL_PrivateJoystickAxis(joystick, 1, ~pad->sThumbLY);
    SDL_PrivateJoystickAxis(joystick, 2, ((int)pad->bLeftTrigger * 257) - 32768);
    SDL_PrivateJoystickAxis(joystick, 3, pad->sThumbRX);
    SDL_PrivateJoystickAxis(joystick, 4, ~pad->sThumbRY);
    SDL_PrivateJoystickAxis(joystick, 5, ((int)pad->bRightTrigger * 257) - 32768);

    for (button = 0; button < (Uint8)SDL_arraysize(XBOX360_buttons); ++button) {
        SDL_PrivateJoystickButton(joystick, button, (pad->wButtons & XBOX360_buttons[button]) ? SDL_PRESSED : SDL_RELEASED);
    }

    if (pad->wButtons & XINPUT_GAMEPAD_DPAD_UP) {
        hat |= SDL_HAT_UP;
    }
    if (pad->wButtons & XINPUT_GAMEPAD_DPAD_DOWN) {
        hat |= SDL_HAT_DOWN;
    }
    if (pad->wButtons & XINPUT_GAMEPAD_DPAD_LEFT) {
        hat |= SDL_HAT_LEFT;
    }
    if (pad->wButtons & XINPUT_GAMEPAD_DPAD_RIGHT) {
        hat |= SDL_HAT_RIGHT;
    }
    SDL_PrivateJoystickHat(joystick, 0, hat);
}

static void XBOX360_JoystickClose(SDL_Joystick *joystick)
{
    if (joystick->hwdata) {
        XINPUT_VIBRATION vibration;

        /* Stop any rumble that's still going */
        SDL_zero(vibration);
        XInputSetState(joystick->hwdata->userid, &vibration);

        SDL_free(joystick->hwdata);
        joystick->hwdata = NULL;
    }
}

static void XBOX360_JoystickQuit(void)
{
    SDL_zeroa(XBOX360_slots);
    XBOX360_GetDeviceStats = NULL;
}

static void XBOX360_SetButtonMapping(SDL_InputMapping *mapping, Uint8 button)
{
    mapping->kind = EMappingKind_Button;
    mapping->target = button;
}

static void XBOX360_SetAxisMapping(SDL_InputMapping *mapping, Uint8 axis)
{
    mapping->kind = EMappingKind_Axis;
    mapping->target = axis;
}

static void XBOX360_SetHatMapping(SDL_InputMapping *mapping, Uint8 mask)
{
    mapping->kind = EMappingKind_Hat;
    mapping->target = (0 << 4) | mask;
}

static SDL_bool XBOX360_JoystickGetGamepadMapping(int device_index, SDL_GamepadMapping *out)
{
    XBOX360_SetButtonMapping(&out->a, 0);
    XBOX360_SetButtonMapping(&out->b, 1);
    XBOX360_SetButtonMapping(&out->x, 2);
    XBOX360_SetButtonMapping(&out->y, 3);
    XBOX360_SetButtonMapping(&out->leftshoulder, 4);
    XBOX360_SetButtonMapping(&out->rightshoulder, 5);
    XBOX360_SetButtonMapping(&out->back, 6);
    XBOX360_SetButtonMapping(&out->start, 7);
    XBOX360_SetButtonMapping(&out->leftstick, 8);
    XBOX360_SetButtonMapping(&out->rightstick, 9);
    XBOX360_SetHatMapping(&out->dpup, SDL_HAT_UP);
    XBOX360_SetHatMapping(&out->dpdown, SDL_HAT_DOWN);
    XBOX360_SetHatMapping(&out->dpleft, SDL_HAT_LEFT);
    XBOX360_SetHatMapping(&out->dpright, SDL_HAT_RIGHT);
    XBOX360_SetAxisMapping(&out->leftx, 0);
    XBOX360_SetAxisMapping(&out->lefty, 1);
    XBOX360_SetAxisMapping(&out->lefttrigger, 2);
    XBOX360_SetAxisMapping(&out->rightx, 3);
    XBOX360_SetAxisMapping(&out->righty, 4);
    XBOX360_SetAxisMapping(&out->righttrigger, 5);
    return SDL_TRUE;
}

SDL_JoystickDriver SDL_XBOX360_JoystickDriver = {
    XBOX360_JoystickInit,
    XBOX360_JoystickGetCount,
    XBOX360_JoystickDetect,
    XBOX360_JoystickGetDeviceName,
    XBOX360_JoystickGetDevicePath,
    XBOX360_JoystickGetDeviceSteamVirtualGamepadSlot,
    XBOX360_JoystickGetDevicePlayerIndex,
    XBOX360_JoystickSetDevicePlayerIndex,
    XBOX360_JoystickGetDeviceGUID,
    XBOX360_JoystickGetDeviceInstanceID,
    XBOX360_JoystickOpen,
    XBOX360_JoystickRumble,
    XBOX360_JoystickRumbleTriggers,
    XBOX360_JoystickGetCapabilities,
    XBOX360_JoystickSetLED,
    XBOX360_JoystickSendEffect,
    XBOX360_JoystickSetSensorsEnabled,
    XBOX360_JoystickUpdate,
    XBOX360_JoystickClose,
    XBOX360_JoystickQuit,
    XBOX360_JoystickGetGamepadMapping
};

#endif /* SDL_JOYSTICK_XBOX360 */

/* vi: set ts=4 sw=4 expandtab: */
