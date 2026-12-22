/*
  testhaptic: checks the PS3 controllers' rumble through the haptic API.

  Press PS when asked. The test then runs the motors in phases, logging
  each one with what the controller should do 8 s before it runs, so it
  can be checked by hand; it also checks the API's answers, and counts the failures.

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely.
*/
#include "SDL.h"

static int failures = 0;

static void Check(SDL_bool ok, const char *what)
{
    if (ok) {
        SDL_Log("HAPTIC ok   %s", what);
    } else {
        SDL_Log("HAPTIC FAIL %s (%s)", what, SDL_GetError());
        ++failures;
    }
}

static void Wait(Uint32 ms)
{
    const Uint32 end = SDL_GetTicks() + ms;

    while (!SDL_TICKS_PASSED(SDL_GetTicks(), end)) {
        SDL_PumpEvents();
        SDL_Delay(10);
    }
}

/* Says what's next, then gives the tester time to read it */
static void Phase(const char *what)
{
    SDL_Log("HAPTIC ---- next, in 8 s: %s", what);
    Wait(8000);
    SDL_Log("HAPTIC ---- now");
}

static void SetLeftRight(SDL_HapticEffect *effect, Uint16 large, Uint16 small, Uint32 length)
{
    SDL_zerop(effect);
    effect->type = SDL_HAPTIC_LEFTRIGHT;
    effect->leftright.large_magnitude = large;
    effect->leftright.small_magnitude = small;
    effect->leftright.length = length;
}

int main(int argc, char *argv[])
{
    SDL_Haptic *haptic;
    SDL_Joystick *joystick;
    SDL_HapticEffect effect;
    Uint32 end;
    int id;

    (void)argc;
    (void)argv;

    /* The haptic subsystem alone, as SDL's testhaptic does */
    if (SDL_Init(SDL_INIT_HAPTIC) < 0) {
        SDL_Log("HAPTIC SDL_Init failed: %s", SDL_GetError());
        return 1;
    }
    Check(SDL_WasInit(SDL_INIT_JOYSTICK) != 0, "haptic started the joysticks");

    SDL_Log("HAPTIC press PS");
    end = SDL_GetTicks() + 120 * 1000;
    while (SDL_NumHaptics() < 1 && !SDL_TICKS_PASSED(SDL_GetTicks(), end)) {
        Wait(100);
    }
    Wait(500);
    SDL_Log("HAPTIC %d haptic devices, %d joysticks", SDL_NumHaptics(), SDL_NumJoysticks());
    Check(SDL_NumHaptics() >= 1, "a haptic device");
    Check(SDL_NumHaptics() == SDL_NumJoysticks(), "a haptic device for each controller");
    if (SDL_NumHaptics() < 1) {
        SDL_Quit();
        SDL_Log("HAPTIC done, %d failures", failures);
        return 1;
    }

    SDL_Log("HAPTIC haptic 0 is \"%s\"", SDL_HapticName(0));
    haptic = SDL_HapticOpen(0);
    Check(haptic != NULL, "haptic opened");
    if (haptic) {
        Check(SDL_HapticQuery(haptic) == SDL_HAPTIC_LEFTRIGHT, "left/right effects only");
        Check(SDL_HapticNumEffects(haptic) == 1, "one effect");
        Check(SDL_HapticRumbleSupported(haptic) == SDL_TRUE, "rumble supported");
        Check(SDL_HapticRumbleInit(haptic) == 0, "rumble init");

        Phase("1: both motors, 75%, for 1 s");
        Check(SDL_HapticRumblePlay(haptic, 0.75f, 1000) == 0, "rumble played");
        Wait(2000);

        Phase("2: the large motor only, weak (25%), for 1 s");
        SDL_HapticRumbleStop(haptic);
        SetLeftRight(&effect, 0x4000, 0, 1000);
        id = SDL_HapticNewEffect(haptic, &effect);
        Check(id >= 0, "left/right effect created");
        Check(SDL_HapticRunEffect(haptic, id, 1) == 0, "effect played");
        Wait(2000);

        Phase("3: the small motor only, for 1 s");
        SetLeftRight(&effect, 0, 0xFFFF, 1000);
        Check(SDL_HapticUpdateEffect(haptic, id, &effect) == 0, "effect updated");
        Check(SDL_HapticRunEffect(haptic, id, 1) == 0, "effect played");
        Wait(2000);

        Phase("4: the large motor, full, 3 times 500 ms (1.5 s)");
        SetLeftRight(&effect, 0xFFFF, 0, 500);
        Check(SDL_HapticUpdateEffect(haptic, id, &effect) == 0, "effect updated");
        Check(SDL_HapticRunEffect(haptic, id, 3) == 0, "effect played 3 times");
        Wait(2500);

        Phase("5: the large motor until stopped: full for 1 s, then weak for 1 s");
        SetLeftRight(&effect, 0xFFFF, 0, SDL_HAPTIC_INFINITY);
        Check(SDL_HapticUpdateEffect(haptic, id, &effect) == 0, "effect updated");
        Check(SDL_HapticRunEffect(haptic, id, 1) == 0, "effect played");
        Wait(1000);
        SetLeftRight(&effect, 0x3000, 0, SDL_HAPTIC_INFINITY);
        Check(SDL_HapticUpdateEffect(haptic, id, &effect) == 0, "playing effect made weaker");
        Wait(1000);
        Check(SDL_HapticStopEffect(haptic, id) == 0, "effect stopped");
        Wait(1000);

        SDL_zero(effect);
        effect.type = SDL_HAPTIC_SINE;
        effect.periodic.length = 1000;
        Check(SDL_HapticNewEffect(haptic, &effect) < 0, "sine effect refused");
        SDL_HapticDestroyEffect(haptic, id);
        SDL_HapticClose(haptic);
    }

    /* Through a joystick, whose player index the game changed: the port
       must still be the right one */
    joystick = SDL_JoystickOpen(0);
    Check(joystick != NULL, "joystick opened");
    if (joystick) {
        SDL_JoystickSetPlayerIndex(joystick, 3);
        Check(SDL_JoystickIsHaptic(joystick) == SDL_TRUE, "joystick is haptic");
        haptic = SDL_HapticOpenFromJoystick(joystick);
        Check(haptic != NULL, "haptic opened from the joystick");
        if (haptic) {
            Check(SDL_HapticIndex(haptic) == 0, "same device index");
            Check(SDL_HapticRumbleInit(haptic) == 0, "rumble init");
            Phase("6: from the joystick: both motors, 50%, for 500 ms");
            Check(SDL_HapticRumblePlay(haptic, 0.5f, 500) == 0, "rumble played");
            Wait(1500);
            SDL_HapticClose(haptic);
        }
        SDL_JoystickClose(joystick);
    }

    SDL_QuitSubSystem(SDL_INIT_HAPTIC);
    Check(SDL_WasInit(SDL_INIT_JOYSTICK) == 0, "the joysticks stopped with haptic");

    /* SDL_Quit() stops the joysticks before haptic */
    Check(SDL_Init(SDL_INIT_HAPTIC) == 0, "haptic started again");
    Wait(500);
    haptic = SDL_HapticOpen(0);
    Check(haptic != NULL, "haptic opened again");
    if (haptic) {
        Check(SDL_HapticRumbleInit(haptic) == 0, "rumble init");
        Phase("7: both motors, full, for 10 s, but SDL_Quit() after 2 s: should stop then");
        Check(SDL_HapticRumblePlay(haptic, 1.0f, 10000) == 0, "rumble played");
        Wait(2000);
    }
    SDL_Quit();
    SDL_Log("HAPTIC SDL_Quit() returned");
    SDL_Delay(10000);
    SDL_Log("HAPTIC done, %d failures", failures);
    return failures ? 1 : 0;
}
