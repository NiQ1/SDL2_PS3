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

#ifdef SDL_JOYSTICK_PS3

/* PS3 controllers through libpad.

   Every connected pad port is one joystick, with hotplug support. The driver
   reports the pad as 6 axes and 16 buttons in this order, and provides the
   matching game controller mapping itself (see PS3_JoystickGetGamepadMapping):

   axes:    0 left X, 1 left Y, 2 right X, 3 right Y, 4 L2, 5 R2
   buttons: 0 cross, 1 circle, 2 square, 3 triangle, 4 select, 5 start,
            6 L3, 7 R3, 8 L1, 9 R1, 10 up, 11 down, 12 left, 13 right, 14 L2, 15 R2

   The PS button is reserved by the system and isn't reported.

   Games can't read the battery level, but a pad on the USB cable is reported
   as wired (see PS3_IsPadWired). */

#include "SDL_events.h"
#include "SDL_joystick.h"
#include "../SDL_sysjoystick.h"
#include "../SDL_joystick_c.h"

#include <cell/pad.h>
#include <cell/sysmodule.h>
#include <sys/syscall.h>

#define PS3_PAD_NAME     "PS3 Controller"
#define PS3_PAD_NAXES    6
#define PS3_PAD_NBUTTONS 16
#define PS3_MAX_PADS     CELL_PAD_MAX_PORT_NUM

/* The system's HID manager, whose system calls aren't in the SDK; the
   numbers come from RPCS3, and were checked on hardware. Its ports are
   libpad's ports. */
#define PS3_SYSCALL_HID_OPEN    500
#define PS3_SYSCALL_HID_CLOSE   501
#define PS3_SYSCALL_HID_IOCTL   503
#define PS3_HID_DEVICE_PAD      1
#define PS3_HID_DEVICE_INFO     2  /* 21 bytes: USB vendor and product IDs, then the connection */
#define PS3_HID_INFO_SIZE       21
#define PS3_HID_INFO_CONNECTION 4
#define PS3_HID_CONNECTION_USB  1  /* 2 is Bluetooth */

typedef struct PS3_PadSlot
{
    SDL_bool connected;
    SDL_JoystickID instance_id;
    Uint32 capabilities; /* CELL_PAD_CAPABILITY_* */
    SDL_bool press_mode; /* pressure sensitive buttons are enabled */
    SDL_bool sensor_mode; /* the motion sensors are reported */
    SDL_bool wired;       /* connected with the USB cable */
} PS3_PadSlot;

struct joystick_hwdata
{
    int port;
};

static PS3_PadSlot pads[PS3_MAX_PADS];
static SDL_bool pad_initialized = SDL_FALSE;
static SDL_bool io_module_loaded = SDL_FALSE;

static int PS3_HidOpen(int device_type, int port, uint32_t *handle)
{
    system_call_3(PS3_SYSCALL_HID_OPEN, (uint64_t)device_type, (uint64_t)port, (uint64_t)(uintptr_t)handle);
    return_to_user_prog(int);
}

static int PS3_HidClose(uint32_t handle)
{
    system_call_1(PS3_SYSCALL_HID_CLOSE, (uint64_t)handle);
    return_to_user_prog(int);
}

static int PS3_HidIoctl(uint32_t handle, uint32_t request, void *buffer, uint64_t size)
{
    system_call_4(PS3_SYSCALL_HID_IOCTL, (uint64_t)handle, (uint64_t)request, (uint64_t)(uintptr_t)buffer, size);
    return_to_user_prog(int);
}

/* Whether the pad is on the USB cable. Plugging the cable in or out makes
   the pad connect again, so this is only checked when it connects; if
   anything fails, the pad isn't reported as wired. */
static SDL_bool PS3_IsPadWired(int port)
{
    Uint8 info[PS3_HID_INFO_SIZE];
    uint32_t handle;
    SDL_bool wired = SDL_FALSE;

    if (PS3_HidOpen(PS3_HID_DEVICE_PAD, port, &handle) != CELL_OK) {
        return SDL_FALSE;
    }
    SDL_zeroa(info);
    if (PS3_HidIoctl(handle, PS3_HID_DEVICE_INFO, info, sizeof(info)) == CELL_OK &&
        info[PS3_HID_INFO_CONNECTION] == PS3_HID_CONNECTION_USB) {
        wired = SDL_TRUE;
    }
    PS3_HidClose(handle);
    return wired;
}

static int PS3_JoystickGetCount(void)
{
    int i, count = 0;

    for (i = 0; i < PS3_MAX_PADS; ++i) {
        if (pads[i].connected) {
            ++count;
        }
    }
    return count;
}

/* Device indices count the connected pads in port order */
static int PS3_JoystickPortForDeviceIndex(int device_index)
{
    int i;

    for (i = 0; i < PS3_MAX_PADS; ++i) {
        if (pads[i].connected) {
            if (device_index == 0) {
                return i;
            }
            --device_index;
        }
    }
    return -1;
}

static void PS3_JoystickDetect(void)
{
    CellPadInfo2 info;
    int i;

    if (!pad_initialized || cellPadGetInfo2(&info) != CELL_PAD_OK) {
        return;
    }

    for (i = 0; i < PS3_MAX_PADS; ++i) {
        const SDL_bool connected = (info.port_status[i] & CELL_PAD_STATUS_CONNECTED) ? SDL_TRUE : SDL_FALSE;

        if (connected && !pads[i].connected) {
            pads[i].connected = SDL_TRUE;
            pads[i].instance_id = SDL_GetNextJoystickInstanceID();
            pads[i].capabilities = info.device_capability[i];
            pads[i].press_mode = SDL_FALSE;
            pads[i].sensor_mode = SDL_FALSE;
            pads[i].wired = PS3_IsPadWired(i);
            if (pads[i].capabilities & CELL_PAD_CAPABILITY_PRESS_MODE) {
                /* Pressure sensitive buttons give us analog L2/R2 */
                if (cellPadSetPortSetting(i, CELL_PAD_SETTING_PRESS_ON) == CELL_PAD_OK) {
                    pads[i].press_mode = SDL_TRUE;
                }
            }
            SDL_PrivateJoystickAdded(pads[i].instance_id);
        } else if (!connected && pads[i].connected) {
            pads[i].connected = SDL_FALSE;
            SDL_PrivateJoystickRemoved(pads[i].instance_id);
        }
    }
}

static int PS3_JoystickInit(void)
{
    int ret;

    SDL_zeroa(pads);

    if (cellSysmoduleIsLoaded(CELL_SYSMODULE_IO) != CELL_SYSMODULE_LOADED) {
        ret = cellSysmoduleLoadModule(CELL_SYSMODULE_IO);
        if (ret != CELL_OK) {
            return SDL_SetError("cellSysmoduleLoadModule(CELL_SYSMODULE_IO) failed: 0x%.8x", ret);
        }
        io_module_loaded = SDL_TRUE;
    }

    ret = cellPadInit(PS3_MAX_PADS);
    if (ret != CELL_PAD_OK && ret != (int)CELL_PAD_ERROR_ALREADY_INITIALIZED) {
        return SDL_SetError("cellPadInit() failed: 0x%.8x", ret);
    }
    pad_initialized = SDL_TRUE;

    PS3_JoystickDetect();
    return 0;
}

static const char *PS3_JoystickGetDeviceName(int device_index)
{
    return PS3_PAD_NAME;
}

static const char *PS3_JoystickGetDevicePath(int device_index)
{
    return NULL;
}

static int PS3_JoystickGetDeviceSteamVirtualGamepadSlot(int device_index)
{
    return -1;
}

static int PS3_JoystickGetDevicePlayerIndex(int device_index)
{
    /* The pad port is the player number shown on the controller LEDs */
    return PS3_JoystickPortForDeviceIndex(device_index);
}

static void PS3_JoystickSetDevicePlayerIndex(int device_index, int player_index)
{
}

static SDL_JoystickGUID PS3_JoystickGetDeviceGUID(int device_index)
{
    /* Name based GUID, so it doesn't pick up USB mappings meant for other drivers */
    return SDL_CreateJoystickGUIDForName(PS3_PAD_NAME);
}

static SDL_JoystickID PS3_JoystickGetDeviceInstanceID(int device_index)
{
    const int port = PS3_JoystickPortForDeviceIndex(device_index);
    return (port >= 0) ? pads[port].instance_id : -1;
}

static int PS3_JoystickOpen(SDL_Joystick *joystick, int device_index)
{
    const int port = PS3_JoystickPortForDeviceIndex(device_index);

    if (port < 0) {
        return SDL_SetError("No joystick available with that index");
    }

    joystick->hwdata = (struct joystick_hwdata *)SDL_calloc(1, sizeof(*joystick->hwdata));
    if (!joystick->hwdata) {
        return SDL_OutOfMemory();
    }
    joystick->hwdata->port = port;
    joystick->naxes = PS3_PAD_NAXES;
    joystick->nhats = 0;
    joystick->nballs = 0;
    joystick->nbuttons = PS3_PAD_NBUTTONS;
    if (pads[port].wired) {
        joystick->epowerlevel = SDL_JOYSTICK_POWER_WIRED;
    }

    /* The accelerometer only: like SDL's HIDAPI driver for the same
       controller, there's no gyroscope, since it only measures yaw */
    if (pads[port].capabilities & CELL_PAD_CAPABILITY_SENSOR_MODE) {
        SDL_PrivateJoystickAddSensor(joystick, SDL_SENSOR_ACCEL, 100.0f);
    }

    cellPadClearBuf(port);
    return 0;
}

/* The pad port of an open joystick of this driver, for the haptic driver:
   games can change the player index, so it can't tell the port from that */
int PS3_JoystickGetPort(SDL_Joystick *joystick)
{
    return joystick->hwdata ? joystick->hwdata->port : -1;
}

/* The large motor's speed for an SDL rumble strength. Measured on a
   DUALSHOCK 3, the motor (0-255) can hardly be felt below about 96, where
   it gives a weak rumble, and feels strong from about 160, so strengths
   are spread over 96-255: the weakest rumble can still be felt. */
#define PS3_LARGE_MOTOR_MIN 96

Uint8 PS3_JoystickLargeMotorSpeed(Uint16 strength)
{
    if (strength == 0) {
        return 0;
    }
    return (Uint8)(PS3_LARGE_MOTOR_MIN + ((255 - PS3_LARGE_MOTOR_MIN) * (Uint32)strength + 65534) / 65535);
}

static int PS3_JoystickRumble(SDL_Joystick *joystick, Uint16 low_frequency_rumble, Uint16 high_frequency_rumble)
{
    const int port = joystick->hwdata->port;
    CellPadActParam param;

    if (!(pads[port].capabilities & CELL_PAD_CAPABILITY_ACTUATOR)) {
        return SDL_Unsupported();
    }

    /* motor[0] is the small (high frequency) motor, which is either on or off;
       motor[1] is the large (low frequency) motor, with a 0-255 speed */
    SDL_zero(param);
    param.motor[0] = high_frequency_rumble ? 1 : 0;
    param.motor[1] = PS3_JoystickLargeMotorSpeed(low_frequency_rumble);
    if (cellPadSetActDirect(port, &param) != CELL_PAD_OK) {
        return SDL_SetError("cellPadSetActDirect() failed");
    }
    return 0;
}

static int PS3_JoystickRumbleTriggers(SDL_Joystick *joystick, Uint16 left_rumble, Uint16 right_rumble)
{
    return SDL_Unsupported();
}

static Uint32 PS3_JoystickGetCapabilities(SDL_Joystick *joystick)
{
    return (pads[joystick->hwdata->port].capabilities & CELL_PAD_CAPABILITY_ACTUATOR) ? SDL_JOYCAP_RUMBLE : 0;
}

static int PS3_JoystickSetLED(SDL_Joystick *joystick, Uint8 red, Uint8 green, Uint8 blue)
{
    return SDL_Unsupported();
}

static int PS3_JoystickSendEffect(SDL_Joystick *joystick, const void *data, int size)
{
    return SDL_Unsupported();
}

static int PS3_JoystickSetSensorsEnabled(SDL_Joystick *joystick, SDL_bool enabled)
{
    const int port = joystick->hwdata->port;
    uint32_t setting = pads[port].press_mode ? CELL_PAD_SETTING_PRESS_ON : 0;

    if (!(pads[port].capabilities & CELL_PAD_CAPABILITY_SENSOR_MODE)) {
        return SDL_Unsupported();
    }
    /* The sensors change all the time, so they're only read when wanted */
    if (enabled) {
        setting |= CELL_PAD_SETTING_SENSOR_ON;
    }
    if (cellPadSetPortSetting(port, setting) != CELL_PAD_OK) {
        return SDL_SetError("cellPadSetPortSetting() failed");
    }
    pads[port].sensor_mode = enabled;
    return 0;
}

/* The accelerometer reads 512 at rest and 113 more for each g along its
   axis; it reads the pull of gravity, where SDL wants the force that holds
   the controller against it */
static float PS3_ConvertAccel(Uint16 value)
{
    return -((float)((int)(value & 0x3FF) - 512) / 113.0f) * SDL_STANDARD_GRAVITY;
}

/* Sticks and pressure values go from 0 to 255 */
static Sint16 PS3_ConvertAxis(Uint16 value)
{
    value &= 0xFF;
    return (Sint16)(((int)value << 8 | value) - 32768);
}

static void PS3_JoystickUpdate(SDL_Joystick *joystick)
{
    static const struct
    {
        int offset;
        Uint16 mask;
    } buttons[PS3_PAD_NBUTTONS] = {
        { CELL_PAD_BTN_OFFSET_DIGITAL2, CELL_PAD_CTRL_CROSS },
        { CELL_PAD_BTN_OFFSET_DIGITAL2, CELL_PAD_CTRL_CIRCLE },
        { CELL_PAD_BTN_OFFSET_DIGITAL2, CELL_PAD_CTRL_SQUARE },
        { CELL_PAD_BTN_OFFSET_DIGITAL2, CELL_PAD_CTRL_TRIANGLE },
        { CELL_PAD_BTN_OFFSET_DIGITAL1, CELL_PAD_CTRL_SELECT },
        { CELL_PAD_BTN_OFFSET_DIGITAL1, CELL_PAD_CTRL_START },
        { CELL_PAD_BTN_OFFSET_DIGITAL1, CELL_PAD_CTRL_L3 },
        { CELL_PAD_BTN_OFFSET_DIGITAL1, CELL_PAD_CTRL_R3 },
        { CELL_PAD_BTN_OFFSET_DIGITAL2, CELL_PAD_CTRL_L1 },
        { CELL_PAD_BTN_OFFSET_DIGITAL2, CELL_PAD_CTRL_R1 },
        { CELL_PAD_BTN_OFFSET_DIGITAL1, CELL_PAD_CTRL_UP },
        { CELL_PAD_BTN_OFFSET_DIGITAL1, CELL_PAD_CTRL_DOWN },
        { CELL_PAD_BTN_OFFSET_DIGITAL1, CELL_PAD_CTRL_LEFT },
        { CELL_PAD_BTN_OFFSET_DIGITAL1, CELL_PAD_CTRL_RIGHT },
        { CELL_PAD_BTN_OFFSET_DIGITAL2, CELL_PAD_CTRL_L2 },
        { CELL_PAD_BTN_OFFSET_DIGITAL2, CELL_PAD_CTRL_R2 },
    };
    const int port = joystick->hwdata->port;
    CellPadData data;
    Uint16 l2, r2;
    int i;

    if (!pads[port].connected) {
        return;
    }
    if (cellPadGetData(port, &data) != CELL_PAD_OK) {
        return;
    }
    if (data.len <= CELL_PAD_BTN_OFFSET_ANALOG_LEFT_Y) {
        /* len is 0 when nothing changed since the last call */
        return;
    }

    SDL_PrivateJoystickAxis(joystick, 0, PS3_ConvertAxis(data.button[CELL_PAD_BTN_OFFSET_ANALOG_LEFT_X]));
    SDL_PrivateJoystickAxis(joystick, 1, PS3_ConvertAxis(data.button[CELL_PAD_BTN_OFFSET_ANALOG_LEFT_Y]));
    SDL_PrivateJoystickAxis(joystick, 2, PS3_ConvertAxis(data.button[CELL_PAD_BTN_OFFSET_ANALOG_RIGHT_X]));
    SDL_PrivateJoystickAxis(joystick, 3, PS3_ConvertAxis(data.button[CELL_PAD_BTN_OFFSET_ANALOG_RIGHT_Y]));

    if (pads[port].press_mode && data.len > CELL_PAD_BTN_OFFSET_PRESS_R2) {
        l2 = data.button[CELL_PAD_BTN_OFFSET_PRESS_L2];
        r2 = data.button[CELL_PAD_BTN_OFFSET_PRESS_R2];
    } else {
        l2 = (data.button[CELL_PAD_BTN_OFFSET_DIGITAL2] & CELL_PAD_CTRL_L2) ? 0xFF : 0;
        r2 = (data.button[CELL_PAD_BTN_OFFSET_DIGITAL2] & CELL_PAD_CTRL_R2) ? 0xFF : 0;
    }
    SDL_PrivateJoystickAxis(joystick, 4, PS3_ConvertAxis(l2));
    SDL_PrivateJoystickAxis(joystick, 5, PS3_ConvertAxis(r2));

    for (i = 0; i < PS3_PAD_NBUTTONS; ++i) {
        const Uint8 state = (data.button[buttons[i].offset] & buttons[i].mask) ? SDL_PRESSED : SDL_RELEASED;
        SDL_PrivateJoystickButton(joystick, (Uint8)i, state);
    }

    /* libpad's axes are SDL's: right, up and towards the player (checked
       by holding the controller in each direction) */
    if (pads[port].sensor_mode && data.len > CELL_PAD_BTN_OFFSET_SENSOR_Z) {
        float accel[3];

        accel[0] = PS3_ConvertAccel(data.button[CELL_PAD_BTN_OFFSET_SENSOR_X]);
        accel[1] = PS3_ConvertAccel(data.button[CELL_PAD_BTN_OFFSET_SENSOR_Y]);
        accel[2] = PS3_ConvertAccel(data.button[CELL_PAD_BTN_OFFSET_SENSOR_Z]);
        SDL_PrivateJoystickSensor(joystick, SDL_SENSOR_ACCEL, 0, accel, SDL_arraysize(accel));
    }
}

static void PS3_JoystickClose(SDL_Joystick *joystick)
{
    if (joystick->hwdata) {
        CellPadActParam param;
        if (pads[joystick->hwdata->port].capabilities & CELL_PAD_CAPABILITY_ACTUATOR) {
            SDL_zero(param);
            cellPadSetActDirect(joystick->hwdata->port, &param);
        }
        if (pads[joystick->hwdata->port].sensor_mode) {
            PS3_JoystickSetSensorsEnabled(joystick, SDL_FALSE);
        }
        SDL_free(joystick->hwdata);
        joystick->hwdata = NULL;
    }
}

static void PS3_JoystickQuit(void)
{
    if (pad_initialized) {
        cellPadEnd();
        pad_initialized = SDL_FALSE;
    }
    if (io_module_loaded) {
        cellSysmoduleUnloadModule(CELL_SYSMODULE_IO);
        io_module_loaded = SDL_FALSE;
    }
    SDL_zeroa(pads);
}

static SDL_bool PS3_JoystickGetGamepadMapping(int device_index, SDL_GamepadMapping *out)
{
#define MAP_BUTTON(field, index) out->field.kind = EMappingKind_Button; out->field.target = index
#define MAP_AXIS(field, index)   out->field.kind = EMappingKind_Axis; out->field.target = index
    MAP_BUTTON(a, 0);
    MAP_BUTTON(b, 1);
    MAP_BUTTON(x, 2);
    MAP_BUTTON(y, 3);
    MAP_BUTTON(back, 4);
    MAP_BUTTON(start, 5);
    MAP_BUTTON(leftstick, 6);
    MAP_BUTTON(rightstick, 7);
    MAP_BUTTON(leftshoulder, 8);
    MAP_BUTTON(rightshoulder, 9);
    MAP_BUTTON(dpup, 10);
    MAP_BUTTON(dpdown, 11);
    MAP_BUTTON(dpleft, 12);
    MAP_BUTTON(dpright, 13);
    MAP_AXIS(leftx, 0);
    MAP_AXIS(lefty, 1);
    MAP_AXIS(rightx, 2);
    MAP_AXIS(righty, 3);
    MAP_AXIS(lefttrigger, 4);
    MAP_AXIS(righttrigger, 5);
#undef MAP_BUTTON
#undef MAP_AXIS
    return SDL_TRUE;
}

SDL_JoystickDriver SDL_PS3_JoystickDriver = {
    PS3_JoystickInit,
    PS3_JoystickGetCount,
    PS3_JoystickDetect,
    PS3_JoystickGetDeviceName,
    PS3_JoystickGetDevicePath,
    PS3_JoystickGetDeviceSteamVirtualGamepadSlot,
    PS3_JoystickGetDevicePlayerIndex,
    PS3_JoystickSetDevicePlayerIndex,
    PS3_JoystickGetDeviceGUID,
    PS3_JoystickGetDeviceInstanceID,
    PS3_JoystickOpen,
    PS3_JoystickRumble,
    PS3_JoystickRumbleTriggers,
    PS3_JoystickGetCapabilities,
    PS3_JoystickSetLED,
    PS3_JoystickSendEffect,
    PS3_JoystickSetSensorsEnabled,
    PS3_JoystickUpdate,
    PS3_JoystickClose,
    PS3_JoystickQuit,
    PS3_JoystickGetGamepadMapping
};

#endif /* SDL_JOYSTICK_PS3 */

/* vi: set ts=4 sw=4 expandtab: */
