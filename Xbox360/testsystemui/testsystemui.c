/*
  testsystemui: checks the Xbox 360's message boxes, on-screen keyboard and
  haptic devices.

  Each step logs "UITEST press <buttons>" with the buttons it expects (hex
  XINPUT_GAMEPAD values, pressed in order), so a person or a script can
  answer the system's UI; "shot <name>" asks for a screenshot first.

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely.
*/
#include "SDL.h"

#define A     "1000"
#define B     "2000"
#define UP    "1"
#define DOWN  "2"
#define START "10"
#define NONE  "0"

static int failures = 0;

static void Check(SDL_bool ok, const char *what)
{
    SDL_Log("UITEST %s %s", ok ? "ok    " : "FAILED", what);
    if (!ok) {
        ++failures;
    }
}

static void Press(const char *buttons, const char *shot)
{
    SDL_Log("UITEST press %s%s%s", buttons, shot ? " shot " : "", shot ? shot : "");
}

static int Box(const char *title, const char *message, Uint32 flags, const SDL_MessageBoxButtonData *buttons,
               int numbuttons, const char *press, const char *shot)
{
    SDL_MessageBoxData data;
    int button = -100;

    SDL_zero(data);
    data.flags = flags;
    data.title = title;
    data.message = message;
    data.numbuttons = numbuttons;
    data.buttons = buttons;
    Press(press, shot);
    if (SDL_ShowMessageBox(&data, &button) < 0) {
        SDL_Log("UITEST SDL_ShowMessageBox failed: %s", SDL_GetError());
        return -100;
    }
    SDL_Log("UITEST button %d", button);
    return button;
}

/* No and Yes, Yes being the Return button, as SDL's desktop examples have them */
static const SDL_MessageBoxButtonData yesno[] = {
    { SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 20, "No" },
    { SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 10, "Yes" },
};

static void Draw(SDL_Renderer *renderer, int frames, Uint8 r, Uint8 g, Uint8 b)
{
    int i;
    for (i = 0; i < frames; ++i) {
        SDL_SetRenderDrawColor(renderer, r, g, b, 255);
        SDL_RenderClear(renderer);
        SDL_RenderPresent(renderer);
    }
}

/* Presents frames until the on-screen keyboard sends Return or Escape, or
   the time's up; returns the key, with the text in text */
static SDL_Keycode WaitForKeyboard(SDL_Renderer *renderer, char *text, size_t size, Uint32 ms)
{
    const Uint32 end = SDL_GetTicks() + ms;
    SDL_Event event;

    *text = '\0';
    while (!SDL_TICKS_PASSED(SDL_GetTicks(), end)) {
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_TEXTINPUT) {
                SDL_strlcat(text, event.text.text, size);
            } else if (event.type == SDL_KEYDOWN &&
                       (event.key.keysym.sym == SDLK_RETURN || event.key.keysym.sym == SDLK_ESCAPE)) {
                return event.key.keysym.sym;
            }
        }
        Draw(renderer, 1, 160, 40, 200);
    }
    return SDLK_UNKNOWN;
}

static void TestMessageBoxes(void)
{
    const SDL_MessageBoxButtonData three[] = {
        { 0, 1, "One" }, { 0, 2, "Two" }, { 0, 3, "Three" }
    };
    const SDL_MessageBoxButtonData four[] = {
        { 0, 1, "1" }, { 0, 2, "2" }, { 0, 3, "3" }, { 0, 4, "4" }
    };
    const SDL_MessageBoxButtonData ordered[] = {
        { 0, 1, "First" }, { 0, 2, "Second" }
    };
    char long_text[1200];
    SDL_Window *window;
    SDL_Renderer *renderer;
    SDL_Surface *surface;
    int i;

    /* Before video: black frames */
    Press(A, "mb_before");
    Check(SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, "Before video",
                                   "This box is on a black screen.", NULL) == 0,
          "simple message box before video");
    Check(Box("Before video", "Yes has the focus.", 0, yesno, 2, A, NULL) == 10, "A picks the Return button");

    if (SDL_Init(SDL_INIT_VIDEO) < 0) {
        SDL_Log("UITEST SDL_Init failed: %s", SDL_GetError());
        ++failures;
        return;
    }
    window = SDL_CreateWindow("testsystemui", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1280, 720, 0);
    renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_PRESENTVSYNC);
    Draw(renderer, 30, 230, 110, 20);

    Check(Box("Renderer", "The game's orange screen is behind this box.", SDL_MESSAGEBOX_INFORMATION, yesno, 2, A, "mb_orange") == 10,
          "box over the renderer's frame");
    Check(Box("Back", "B closes this box.", 0, yesno, 2, B, NULL) == 20, "B picks the Escape button");
    Check(Box("Up", "Up moves to No.", 0, yesno, 2, UP " " A, NULL) == 20, "the other button");
    Check(Box("Three", "Three buttons with their labels.", SDL_MESSAGEBOX_WARNING, three, 3, DOWN " " DOWN " " A, "mb_three") == 3,
          "three labeled buttons");
    Check(Box("Four", "Not shown", 0, four, 4, NONE, NULL) == -100, "four buttons are refused");
    SDL_Log("UITEST (%s)", SDL_GetError());
    Check(Box("Error", "An error.", SDL_MESSAGEBOX_ERROR, yesno, 2, A, "mb_error") == 10, "error box");
    Check(Box("Right to left", "Second is first.", SDL_MESSAGEBOX_BUTTONS_RIGHT_TO_LEFT, ordered, 2, A, "mb_rtl") == 2,
          "right to left buttons");
    Check(Box("No buttons", "There's still OK.", 0, NULL, 0, A, NULL) == -1, "no buttons");
    Check(Box("No buttons", "B closes it too.", 0, NULL, 0, B, NULL) == -1, "no buttons, B");

    for (i = 0; i < (int)sizeof(long_text) - 1; ++i) {
        long_text[i] = (i % 60 == 59) ? '\n' : (char)('a' + i % 26);
    }
    long_text[sizeof(long_text) - 1] = '\0';
    Check(Box("A very long title that goes on and on and on, longer than the box has room for", long_text, 0,
              yesno, 2, A, "mb_long") == 10, "long title and message");
    Check(Box("\xc3\x9cn\xc3\xaf" "c\xc3\xb6" "d\xc3\xa9 \xe2\x9c\x93", "\xd7\xa9\xd7\x9c\xd7\x95\xd7\x9d, \xce\xba\xce\xb1\xce\xbb\xce\xb7\xce\xbc\xce\xad\xcf\x81\xce\xb1, \xe3\x81\x93\xe3\x82\x93\xe3\x81\xab\xe3\x81\xa1\xe3\x81\xaf", 0,
              yesno, 2, A, "mb_unicode") == 10, "UTF-8 text");

    /* The renderer goes on after the boxes */
    Draw(renderer, 60, 20, 110, 230);
    Check(Box("Renderer", "The screen behind this box is blue now.", 0, yesno, 2, A, "mb_blue") == 10,
          "the renderer went on after a box");

    /* Over a window framebuffer */
    SDL_DestroyRenderer(renderer);
    surface = SDL_GetWindowSurface(window);
    if (surface) {
        SDL_FillRect(surface, NULL, SDL_MapRGB(surface->format, 30, 200, 60));
        SDL_UpdateWindowSurface(window);
    }
    Check(surface && Box("Framebuffer", "The screen behind this box is green.", 0, yesno, 2, A, "mb_green") == 10,
          "box over a window framebuffer");
    SDL_DestroyWindow(window);
    SDL_QuitSubSystem(SDL_INIT_VIDEO);

    Check(Box("Video quit", "Black again, without a renderer.", 0, yesno, 2, A, "mb_quit") == 10, "box after video quit");
}

static void TestKeyboard(void)
{
    SDL_Window *window;
    SDL_Renderer *renderer;
    char text[1024];
    SDL_Keycode key;
    int i;

    Check(SDL_InitSubSystem(SDL_INIT_VIDEO) == 0, "video initialized again");
    window = SDL_CreateWindow("testsystemui", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1280, 720, 0);
    renderer = window ? SDL_CreateRenderer(window, -1, SDL_RENDERER_PRESENTVSYNC) : NULL;
    if (!renderer) {
        SDL_Log("UITEST renderer: %s", SDL_GetError());
        ++failures;
        return;
    }
    Draw(renderer, 30, 160, 40, 200);
    Check(SDL_HasScreenKeyboardSupport(), "screen keyboard support");

    /* Typing: A types the highlighted key, Start is Done */
    SDL_SetHint(SDL_HINT_SCREEN_KEYBOARD_PROMPT, "Type something");
    Press(A " " A " " START, "osk_open");
    SDL_StartTextInput();
    Check(SDL_IsScreenKeyboardShown(window), "keyboard shown");
    key = WaitForKeyboard(renderer, text, sizeof(text), 30000);
    SDL_Log("UITEST typed \"%s\"", text);
    Check(key == SDLK_RETURN && text[0] != '\0', "typed text, then Return");
    Check(!SDL_IsScreenKeyboardShown(window), "keyboard closed after Done");
    SDL_StopTextInput();

    /* Canceled with B (on an empty text) */
    SDL_SetHint(SDL_HINT_SCREEN_KEYBOARD_PROMPT, NULL);
    Press(B, "osk_default_prompt");
    SDL_StartTextInput();
    key = WaitForKeyboard(renderer, text, sizeof(text), 30000);
    Check(key == SDLK_ESCAPE && text[0] == '\0', "B cancels: Escape");
    SDL_StopTextInput();

    /* Done without text */
    Press(START, NULL);
    SDL_StartTextInput();
    key = WaitForKeyboard(renderer, text, sizeof(text), 30000);
    Check(key == SDLK_RETURN && text[0] == '\0', "Done without text: Return");
    SDL_StopTextInput();

    /* Closed by the game: no keys */
    SDL_StartTextInput();
    Draw(renderer, 120, 160, 40, 200);
    SDL_StopTextInput();
    Check(!SDL_IsScreenKeyboardShown(window), "hidden by the game");
    Press(NONE, "osk_hidden");
    key = WaitForKeyboard(renderer, text, sizeof(text), 5000);
    Check(key == SDLK_UNKNOWN && text[0] == '\0', "no keys after the game hid it");

    /* Shown again right after it was hidden */
    SDL_StartTextInput();
    SDL_StopTextInput();
    Press(START, "osk_reopened");
    SDL_StartTextInput();
    Check(SDL_IsScreenKeyboardShown(window), "shown again while closing");
    key = WaitForKeyboard(renderer, text, sizeof(text), 30000);
    Check(key == SDLK_RETURN, "reopened keyboard works");
    SDL_StopTextInput();

    /* Off with SDL_HINT_ENABLE_SCREEN_KEYBOARD */
    SDL_SetHint(SDL_HINT_ENABLE_SCREEN_KEYBOARD, "0");
    SDL_StartTextInput();
    Check(!SDL_IsScreenKeyboardShown(window), "not shown with SDL_HINT_ENABLE_SCREEN_KEYBOARD 0");
    for (i = 0; i < 60; ++i) {
        Draw(renderer, 1, 160, 40, 200);
    }
    SDL_StopTextInput();
    SDL_SetHint(SDL_HINT_ENABLE_SCREEN_KEYBOARD, NULL);

    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
}

static void TestHaptic(void)
{
    SDL_Haptic *haptic;
    SDL_Joystick *joystick;
    SDL_HapticEffect effect;
    int count, id;

    Check(SDL_InitSubSystem(SDL_INIT_JOYSTICK | SDL_INIT_HAPTIC) == 0, "haptic initialized");
    count = SDL_NumHaptics();
    SDL_Log("UITEST %d haptic devices, %d joysticks", count, SDL_NumJoysticks());
    Check(count == SDL_NumJoysticks(), "a haptic device for each controller");
    if (count == 0) {
        return;
    }
    SDL_Log("UITEST haptic 0 is \"%s\"", SDL_HapticName(0));
    haptic = SDL_HapticOpen(0);
    Check(haptic != NULL, "haptic opened");
    if (!haptic) {
        return;
    }
    Check(SDL_HapticQuery(haptic) == SDL_HAPTIC_LEFTRIGHT, "left/right effects");
    Check(SDL_HapticRumbleSupported(haptic) == SDL_TRUE, "rumble supported");
    Check(SDL_HapticRumbleInit(haptic) == 0, "rumble init");
    Check(SDL_HapticRumblePlay(haptic, 0.75f, 500) == 0, "rumble played");
    SDL_Delay(700);
    Check(SDL_HapticRumbleStop(haptic) == 0, "rumble stopped");

    SDL_zero(effect);
    effect.type = SDL_HAPTIC_LEFTRIGHT;
    effect.leftright.length = 300;
    effect.leftright.large_magnitude = 0x8000;
    effect.leftright.small_magnitude = 0x4000;
    id = SDL_HapticNewEffect(haptic, &effect);
    Check(id >= 0, "left/right effect");
    Check(SDL_HapticRunEffect(haptic, id, 2) == 0, "effect played twice");
    SDL_Delay(800);
    effect.type = SDL_HAPTIC_SINE;
    Check(SDL_HapticNewEffect(haptic, &effect) < 0, "sine refused");
    SDL_HapticClose(haptic);

    joystick = SDL_JoystickOpen(0);
    Check(joystick && SDL_JoystickIsHaptic(joystick) == 1, "joystick is haptic");
    haptic = joystick ? SDL_HapticOpenFromJoystick(joystick) : NULL;
    Check(haptic != NULL, "haptic from joystick");
    if (haptic) {
        Check(SDL_HapticRumbleInit(haptic) == 0 && SDL_HapticRumblePlay(haptic, 0.5f, 300) == 0, "rumble from joystick");
        SDL_Delay(400);
        SDL_HapticClose(haptic);
    }
    if (joystick) {
        SDL_JoystickClose(joystick);
    }
}

int main(int argc, char *argv[])
{
    (void)argc;
    (void)argv;

    TestHaptic();
    TestMessageBoxes();
    TestKeyboard();

    SDL_Log("UITEST %d failures", failures);
    SDL_Log("UITEST done");
    SDL_Quit();
    SDL_Log("UITEST exited cleanly");
    return 0;
}
