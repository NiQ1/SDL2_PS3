/*
  Keyboard and mouse test for the PS3 and Xbox 360 ports (the Xbox 360 has
  no mouse).

  Logs every keyboard, text input and mouse event, with the key's scancode,
  keycode and modifiers, and flashes the screen on each key press. Two lines
  cross where SDL has the mouse, which is where the cursor's hot spot should
  be, and turn red while a button is held. F2 turns relative mouse mode on
  and off, F3 warps the mouse to the middle of the window, F4 hides and shows
  the cursor, and F5 switches between the default cursor and a crosshair.
  Escape, or 120 seconds without it, ends the test.

  With the argument "cursor", the test moves the mouse to the middle and the
  corners of the window by itself, with both cursors, a few seconds apart.
  With "full" too, the window covers the screen.

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from the
  use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely.
*/
#include "SDL.h"

#define TEST_DURATION_MS 120000

static const char *ModString(Uint16 mod, char *buf, size_t size)
{
    buf[0] = '\0';
    if (mod & KMOD_LSHIFT) SDL_strlcat(buf, " LSHIFT", size);
    if (mod & KMOD_RSHIFT) SDL_strlcat(buf, " RSHIFT", size);
    if (mod & KMOD_LCTRL) SDL_strlcat(buf, " LCTRL", size);
    if (mod & KMOD_RCTRL) SDL_strlcat(buf, " RCTRL", size);
    if (mod & KMOD_LALT) SDL_strlcat(buf, " LALT", size);
    if (mod & KMOD_RALT) SDL_strlcat(buf, " RALT", size);
    if (mod & KMOD_LGUI) SDL_strlcat(buf, " LGUI", size);
    if (mod & KMOD_RGUI) SDL_strlcat(buf, " RGUI", size);
    if (mod & KMOD_CAPS) SDL_strlcat(buf, " CAPS", size);
    if (mod & KMOD_NUM) SDL_strlcat(buf, " NUM", size);
    if (!buf[0]) SDL_strlcat(buf, " none", size);
    return buf;
}

/* A 33x33 crosshair, with its hot spot in the middle */
static SDL_Cursor *CreateCrosshair(void)
{
    SDL_Surface *surface = SDL_CreateRGBSurfaceWithFormat(0, 33, 33, 32, SDL_PIXELFORMAT_ARGB8888);
    SDL_Cursor *cursor;
    int i, j;

    if (!surface) {
        return NULL;
    }
    SDL_FillRect(surface, NULL, 0);
    for (i = 0; i < 33; ++i) {
        for (j = -1; j <= 1; ++j) {
            const Uint32 color = j ? 0xFF000000 : 0xFFFFFF00;
            ((Uint32 *)((Uint8 *)surface->pixels + (16 + j) * surface->pitch))[i] = color;
            ((Uint32 *)((Uint8 *)surface->pixels + i * surface->pitch))[16 + j] = color;
        }
    }
    cursor = SDL_CreateColorCursor(surface, 16, 16);
    SDL_FreeSurface(surface);
    return cursor;
}

/* Positions are in thousandths of the window, from its top left corner */
typedef struct ScriptStep
{
    int x, y;
    SDL_bool crosshair;
    SDL_bool shown;
} ScriptStep;

static const ScriptStep script[] = {
    { 500, 500, SDL_FALSE, SDL_TRUE },
    { 0, 0, SDL_FALSE, SDL_TRUE },
    { 1000, 1000, SDL_FALSE, SDL_TRUE },
    { 500, 500, SDL_TRUE, SDL_TRUE },
    { 0, 0, SDL_TRUE, SDL_TRUE },
    { 4, 10, SDL_TRUE, SDL_TRUE },
    { 1000, 1000, SDL_TRUE, SDL_TRUE },
    { 500, 500, SDL_TRUE, SDL_FALSE },
    { 150, 200, SDL_FALSE, SDL_TRUE },
};
#define SCRIPT_STEP_MS 3000

int main(int argc, char *argv[])
{
    SDL_Window *window;
    SDL_Renderer *renderer;
    Uint64 start;
    Uint8 flash = 0;
    SDL_bool done = SDL_FALSE;
    char text[256] = "";
    SDL_Cursor *crosshair;
    SDL_bool scripted = (argc > 1 && SDL_strcmp(argv[1], "cursor") == 0) ? SDL_TRUE : SDL_FALSE;
    int step = -1;

    if (SDL_Init(SDL_INIT_VIDEO) < 0) {
        SDL_Log("INPUT SDL_Init failed: %s", SDL_GetError());
        return 1;
    }
    {
        int w = 1280, h = 720;
        SDL_DisplayMode mode;

        if (argc > 2 && SDL_strcmp(argv[2], "full") == 0 && SDL_GetDesktopDisplayMode(0, &mode) == 0) {
            w = mode.w;
            h = mode.h;
        }
        window = SDL_CreateWindow("testinput", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, w, h, 0);
    }
    renderer = window ? SDL_CreateRenderer(window, -1, SDL_RENDERER_PRESENTVSYNC) : NULL;
    if (!renderer) {
        SDL_Log("INPUT setup failed: %s", SDL_GetError());
        return 1;
    }
    crosshair = CreateCrosshair();
    if (!crosshair) {
        SDL_Log("INPUT couldn't create the crosshair: %s", SDL_GetError());
    }
    /* Text comes from the keyboard, not the system's on-screen keyboard */
    SDL_SetHint(SDL_HINT_ENABLE_SCREEN_KEYBOARD, "0");
    SDL_StartTextInput();
    SDL_Log("INPUT ready: type, then press Escape to finish");

    start = SDL_GetTicks64();
    while (!done && SDL_GetTicks64() - start < TEST_DURATION_MS) {
        SDL_Event event;
        char mods[96];

        if (scripted) {
            const int now = (int)((SDL_GetTicks64() - start) / SCRIPT_STEP_MS);
            if (now >= (int)SDL_arraysize(script)) {
                break;
            }
            if (now != step) {
                int w, h, x, y;

                step = now;
                SDL_GetWindowSize(window, &w, &h);
                x = SDL_min(script[step].x * w / 1000, w - 1);
                y = SDL_min(script[step].y * h / 1000, h - 1);
                SDL_SetCursor(script[step].crosshair ? crosshair : SDL_GetDefaultCursor());
                SDL_ShowCursor(script[step].shown ? SDL_ENABLE : SDL_DISABLE);
                SDL_WarpMouseInWindow(window, x, y);
                SDL_Log("INPUT step %d: %s cursor %s at %d,%d", step,
                        script[step].crosshair ? "crosshair" : "default",
                        script[step].shown ? "shown" : "hidden", x, y);
            }
        }

        while (SDL_PollEvent(&event)) {
            switch (event.type) {
            case SDL_KEYDOWN:
            case SDL_KEYUP:
                SDL_Log("INPUT %-7s scancode %3d %-14s keycode 0x%08x %-14s repeat %d, mod%s",
                        event.type == SDL_KEYDOWN ? "down" : "up",
                        event.key.keysym.scancode, SDL_GetScancodeName(event.key.keysym.scancode),
                        (unsigned int)event.key.keysym.sym, SDL_GetKeyName(event.key.keysym.sym),
                        event.key.repeat, ModString(event.key.keysym.mod, mods, sizeof(mods)));
                if (event.type == SDL_KEYDOWN) {
                    flash = 255;
                    if (event.key.keysym.sym == SDLK_ESCAPE) {
                        done = SDL_TRUE;
                    } else if (event.key.keysym.sym == SDLK_F2 && !event.key.repeat) {
                        const SDL_bool relative = SDL_GetRelativeMouseMode() ? SDL_FALSE : SDL_TRUE;
                        if (SDL_SetRelativeMouseMode(relative) < 0) {
                            SDL_Log("INPUT relative mouse mode %s failed: %s", relative ? "on" : "off", SDL_GetError());
                        } else {
                            SDL_Log("INPUT relative mouse mode %s", relative ? "on" : "off");
                        }
                    } else if (event.key.keysym.sym == SDLK_F3 && !event.key.repeat) {
                        int w, h;
                        SDL_GetWindowSize(window, &w, &h);
                        SDL_WarpMouseInWindow(window, w / 2, h / 2);
                        SDL_Log("INPUT warped the mouse to %d,%d", w / 2, h / 2);
                    } else if (event.key.keysym.sym == SDLK_F4 && !event.key.repeat) {
                        const int shown = SDL_ShowCursor(SDL_QUERY) ? SDL_DISABLE : SDL_ENABLE;
                        SDL_ShowCursor(shown);
                        SDL_Log("INPUT cursor %s", shown ? "shown" : "hidden");
                    } else if (event.key.keysym.sym == SDLK_F5 && !event.key.repeat) {
                        const SDL_bool use_crosshair = (SDL_GetCursor() != crosshair) ? SDL_TRUE : SDL_FALSE;
                        SDL_SetCursor(use_crosshair ? crosshair : SDL_GetDefaultCursor());
                        SDL_Log("INPUT %s cursor", use_crosshair ? "crosshair" : "default");
                    }
                }
                break;
            case SDL_TEXTINPUT:
                SDL_strlcat(text, event.text.text, sizeof(text));
                SDL_Log("INPUT text    \"%s\"", event.text.text);
                break;
            case SDL_MOUSEMOTION:
                SDL_Log("INPUT mouse motion to %d,%d (by %d,%d), buttons 0x%x%s",
                        event.motion.x, event.motion.y, event.motion.xrel, event.motion.yrel,
                        (unsigned int)event.motion.state, SDL_GetRelativeMouseMode() ? ", relative" : "");
                break;
            case SDL_MOUSEBUTTONDOWN:
            case SDL_MOUSEBUTTONUP:
                SDL_Log("INPUT mouse button %d %s at %d,%d, clicks %d", event.button.button,
                        event.type == SDL_MOUSEBUTTONDOWN ? "down" : "up",
                        event.button.x, event.button.y, event.button.clicks);
                break;
            case SDL_MOUSEWHEEL:
                SDL_Log("INPUT mouse wheel %d,%d", event.wheel.x, event.wheel.y);
                break;
            case SDL_QUIT:
                done = SDL_TRUE;
                break;
            default:
                break;
            }
        }

        SDL_SetRenderDrawColor(renderer, flash, flash / 2, 64, 255);
        SDL_RenderClear(renderer);
        {
            int x, y, w, h;
            const Uint32 buttons = SDL_GetMouseState(&x, &y);

            SDL_GetWindowSize(window, &w, &h);
            if (buttons) {
                SDL_SetRenderDrawColor(renderer, 255, 0, 0, 255);
            } else {
                SDL_SetRenderDrawColor(renderer, 0, 255, 0, 255);
            }
            SDL_RenderDrawLine(renderer, 0, y, w - 1, y);
            SDL_RenderDrawLine(renderer, x, 0, x, h - 1);
        }
        SDL_RenderPresent(renderer);
        flash = (flash > 16) ? (Uint8)(flash - 16) : 0;
    }

    SDL_Log("INPUT typed text: \"%s\"", text);
    SDL_Log("INPUT done");
    SDL_StopTextInput();
    if (crosshair) {
        SDL_FreeCursor(crosshair);
    }
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
