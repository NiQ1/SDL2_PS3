/*
  Keyboard and mouse test for the PS3 port.

  Logs every keyboard, text input and mouse event, with the key's scancode,
  keycode and modifiers, and flashes the screen on each key press. A square
  shows where SDL has the mouse, and turns red while a button is held. F2
  turns relative mouse mode on and off, and F3 warps the mouse to the middle
  of the window. Escape, or 120 seconds without it, ends the test.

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

int main(int argc, char *argv[])
{
    SDL_Window *window;
    SDL_Renderer *renderer;
    Uint64 start;
    Uint8 flash = 0;
    SDL_bool done = SDL_FALSE;
    char text[256] = "";

    (void)argc;
    (void)argv;
    if (SDL_Init(SDL_INIT_VIDEO) < 0) {
        SDL_Log("INPUT SDL_Init failed: %s", SDL_GetError());
        return 1;
    }
    window = SDL_CreateWindow("testinput", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, 1280, 720, 0);
    renderer = window ? SDL_CreateRenderer(window, -1, SDL_RENDERER_PRESENTVSYNC) : NULL;
    if (!renderer) {
        SDL_Log("INPUT setup failed: %s", SDL_GetError());
        return 1;
    }
    SDL_StartTextInput();
    SDL_Log("INPUT ready: type, then press Escape to finish");

    start = SDL_GetTicks64();
    while (!done && SDL_GetTicks64() - start < TEST_DURATION_MS) {
        SDL_Event event;
        char mods[96];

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
            int x, y;
            const Uint32 buttons = SDL_GetMouseState(&x, &y);
            SDL_Rect pointer;

            pointer.x = x - 8;
            pointer.y = y - 8;
            pointer.w = 16;
            pointer.h = 16;
            if (buttons) {
                SDL_SetRenderDrawColor(renderer, 255, 0, 0, 255);
            } else {
                SDL_SetRenderDrawColor(renderer, 255, 255, 255, 255);
            }
            SDL_RenderFillRect(renderer, &pointer);
        }
        SDL_RenderPresent(renderer);
        flash = (flash > 16) ? (Uint8)(flash - 16) : 0;
    }

    SDL_Log("INPUT typed text: \"%s\"", text);
    SDL_Log("INPUT done");
    SDL_StopTextInput();
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
