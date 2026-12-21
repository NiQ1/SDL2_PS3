/*
  testbattery: checks the PS3's and Xbox 360's controllers' power level.

  Games can't read a PS3 controller's battery level, so SDL reports a
  controller on the USB cable as wired, and otherwise as unknown. Each time
  a controller connects, the test logs its power level; plug the cable in
  and out, then press Start. It checks that both were seen.

  On the Xbox 360, wired controllers are reported as wired and wireless
  ones with their battery level, which comes a moment after they connect.
  The test logs them, ends after 15 seconds (or when Start is pressed), and
  checks that each controller had a wired or battery power level.

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely.
*/
#include "SDL.h"

static const char *PowerName(SDL_JoystickPowerLevel level)
{
    switch (level) {
    case SDL_JOYSTICK_POWER_UNKNOWN: return "unknown";
    case SDL_JOYSTICK_POWER_EMPTY: return "empty";
    case SDL_JOYSTICK_POWER_LOW: return "low";
    case SDL_JOYSTICK_POWER_MEDIUM: return "medium";
    case SDL_JOYSTICK_POWER_FULL: return "full";
    case SDL_JOYSTICK_POWER_WIRED: return "wired";
    default: return "?";
    }
}

int main(int argc, char *argv[])
{
    SDL_bool seen_wired = SDL_FALSE, seen_unknown = SDL_FALSE, done = SDL_FALSE;
    int failures = 0;
    Uint32 end;
#ifndef __PS3__
    SDL_GameController *controllers[8];
    int count = 0, i;
#endif

    (void)argc;
    (void)argv;
    if (SDL_Init(SDL_INIT_GAMECONTROLLER) < 0) {
        SDL_Log("BATTERY SDL_Init failed: %s", SDL_GetError());
        return 1;
    }
#ifdef __PS3__
    SDL_Log("BATTERY press PS, plug the USB cable in and out, then press Start");
    end = SDL_GetTicks() + 30 * 60 * 1000;
#else
    SDL_Log("BATTERY logging the controllers' power level for 15 seconds");
    end = SDL_GetTicks() + 15 * 1000;
#endif
    while (!done && !SDL_TICKS_PASSED(SDL_GetTicks(), end)) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_CONTROLLERDEVICEADDED) {
                SDL_GameController *controller = SDL_GameControllerOpen(event.cdevice.which);
                if (controller) {
                    SDL_Joystick *joystick = SDL_GameControllerGetJoystick(controller);
                    SDL_JoystickPowerLevel level = SDL_JoystickCurrentPowerLevel(joystick);
                    SDL_Log("BATTERY controller %d (player %d) connected: power %s",
                            (int)SDL_JoystickInstanceID(joystick), SDL_GameControllerGetPlayerIndex(controller) + 1,
                            PowerName(level));
#ifdef __PS3__
                    if (level == SDL_JOYSTICK_POWER_WIRED) {
                        seen_wired = SDL_TRUE;
                    } else if (level == SDL_JOYSTICK_POWER_UNKNOWN) {
                        seen_unknown = SDL_TRUE;
                    } else {
                        SDL_Log("BATTERY FAILED unexpected power level");
                        ++failures;
                    }
#else
                    if (count < (int)SDL_arraysize(controllers)) {
                        controllers[count++] = controller;
                    }
#endif
                }
            } else if (event.type == SDL_JOYBATTERYUPDATED) {
                SDL_Log("BATTERY controller %d power changed: %s", (int)event.jbattery.which, PowerName(event.jbattery.level));
            } else if (event.type == SDL_CONTROLLERDEVICEREMOVED) {
                SDL_Log("BATTERY controller %d disconnected", (int)event.cdevice.which);
            } else if (event.type == SDL_CONTROLLERBUTTONDOWN && event.cbutton.button == SDL_CONTROLLER_BUTTON_START) {
                done = SDL_TRUE;
            }
        }
        SDL_Delay(10);
    }
#ifdef __PS3__
    SDL_Log("BATTERY %s wired", seen_wired ? "ok     saw" : "FAILED never saw");
    SDL_Log("BATTERY %s unknown (on Bluetooth)", seen_unknown ? "ok     saw" : "FAILED never saw");
    failures += !seen_wired + !seen_unknown;
#else
    if (count == 0) {
        SDL_Log("BATTERY FAILED no controllers");
        ++failures;
    }
    for (i = 0; i < count; ++i) {
        SDL_Joystick *joystick = SDL_GameControllerGetJoystick(controllers[i]);
        const SDL_JoystickPowerLevel level = SDL_JoystickCurrentPowerLevel(joystick);
        const SDL_bool ok = (level != SDL_JOYSTICK_POWER_UNKNOWN) ? SDL_TRUE : SDL_FALSE;

        SDL_Log("BATTERY %s controller %d: power %s", ok ? "ok    " : "FAILED", (int)SDL_JoystickInstanceID(joystick), PowerName(level));
        failures += !ok;
    }
#endif
    SDL_Log("BATTERY %d failures", failures);
    SDL_Quit();
    SDL_Log("BATTERY exited cleanly");
    return 0;
}
