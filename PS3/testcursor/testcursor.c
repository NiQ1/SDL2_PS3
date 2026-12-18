/*
  testcursor: checks the PS3's hardware mouse cursor.

  Two lines cross where SDL has the mouse, which is where the cursor's hot
  spot should be. The test moves the mouse to the middle and the corners of
  the window, in every video mode the TV offers, and logs a "CURSOR shot"
  line for each, holding it for a few seconds so the screen can be
  captured. Then the user holds the left button and unplugs the mouse: SDL
  should release the button and the cursor should disappear, and come back
  when the mouse is connected again.

  With "framebuffer", the window is drawn through its surface instead of the
  renderer.

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely.
*/
#include "SDL.h"

#define HOLD_MS 3000
#define WAIT_MS (10 * 60 * 1000)

static SDL_Window *window;
static SDL_Renderer *renderer;
static SDL_bool use_framebuffer = SDL_FALSE;
static int failures = 0;
static int shots = 0;

static void Check(SDL_bool ok, const char *what)
{
    SDL_Log("CURSOR %s %s", ok ? "ok    " : "FAILED", what);
    if (!ok) {
        ++failures;
    }
}

static void Draw(void)
{
    int w, h, x, y;
    Uint32 buttons = SDL_GetMouseState(&x, &y);
    const SDL_bool held = (buttons & SDL_BUTTON_LMASK) ? SDL_TRUE : SDL_FALSE;

    SDL_GetWindowSize(window, &w, &h);
    if (use_framebuffer) {
        SDL_Surface *surface = SDL_GetWindowSurface(window);
        SDL_Rect r;
        if (!surface) {
            return;
        }
        SDL_FillRect(surface, NULL, SDL_MapRGB(surface->format, 20, 60, 40));
        r.x = 0; r.y = y; r.w = surface->w; r.h = 1;
        SDL_FillRect(surface, &r, held ? SDL_MapRGB(surface->format, 255, 0, 0) : SDL_MapRGB(surface->format, 255, 255, 255));
        r.x = x; r.y = 0; r.w = 1; r.h = surface->h;
        SDL_FillRect(surface, &r, held ? SDL_MapRGB(surface->format, 255, 0, 0) : SDL_MapRGB(surface->format, 255, 255, 255));
        SDL_UpdateWindowSurface(window);
    } else {
        SDL_SetRenderDrawColor(renderer, 20, 40, 70, 255);
        SDL_RenderClear(renderer);
        if (held) {
            SDL_SetRenderDrawColor(renderer, 255, 0, 0, 255);
        } else {
            SDL_SetRenderDrawColor(renderer, 255, 255, 255, 255);
        }
        SDL_RenderDrawLine(renderer, 0, y, w - 1, y);
        SDL_RenderDrawLine(renderer, x, 0, x, h - 1);
        SDL_RenderPresent(renderer);
    }
}

/* Draws and handles events for a while; returns SDL_FALSE on quit */
static SDL_bool Run(Uint32 ms)
{
    const Uint32 end = SDL_GetTicks() + ms;
    while (!SDL_TICKS_PASSED(SDL_GetTicks(), end)) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_QUIT) {
                return SDL_FALSE;
            }
        }
        Draw();
        if (use_framebuffer) {
            SDL_Delay(16);
        }
    }
    return SDL_TRUE;
}

/* Waits for an event of the given type, drawing; returns SDL_FALSE on timeout */
static SDL_bool WaitFor(Uint32 type, Uint8 button)
{
    const Uint32 end = SDL_GetTicks() + WAIT_MS;
    while (!SDL_TICKS_PASSED(SDL_GetTicks(), end)) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            if (event.type == type && (type != SDL_MOUSEBUTTONDOWN || event.button.button == button)) {
                return SDL_TRUE;
            }
        }
        Draw();
        if (use_framebuffer) {
            SDL_Delay(16);
        }
    }
    return SDL_FALSE;
}

/* Moves the mouse to thousandths of the window and holds it for a capture */
static void Shot(const char *mode, int tx, int ty)
{
    int w, h, x, y;
    SDL_GetWindowSize(window, &w, &h);
    x = SDL_min(tx * w / 1000, w - 1);
    y = SDL_min(ty * h / 1000, h - 1);
    SDL_WarpMouseInWindow(window, x, y);
    Run(300);
    SDL_Log("CURSOR shot %d: %s, %dx%d window, mouse at %d,%d", ++shots, mode, w, h, x, y);
    Run(HOLD_MS);
}

static void Positions(const char *mode)
{
    Shot(mode, 500, 500);
    Shot(mode, 3, 5);
    Shot(mode, 1000, 1000);
}

int main(int argc, char *argv[])
{
    SDL_DisplayMode desktop;
    char name[64];
    int i, count;

    for (i = 1; i < argc; ++i) {
        if (SDL_strcmp(argv[i], "framebuffer") == 0) {
            use_framebuffer = SDL_TRUE;
        }
    }
    if (SDL_Init(SDL_INIT_VIDEO) < 0) {
        SDL_Log("CURSOR SDL_Init failed: %s", SDL_GetError());
        return 1;
    }
    SDL_GetDesktopDisplayMode(0, &desktop);
    window = SDL_CreateWindow("testcursor", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, 1280, 720, 0);
    if (!use_framebuffer) {
        renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_PRESENTVSYNC);
    }
    if (!window || (!use_framebuffer && !renderer)) {
        SDL_Log("CURSOR setup failed: %s", SDL_GetError());
        return 1;
    }
    SDL_Log("CURSOR drawing with %s, desktop %dx%d", use_framebuffer ? "the window surface" : "the renderer", desktop.w, desktop.h);

    SDL_Log("CURSOR move the mouse to start (it needs to be connected)");
    if (!WaitFor(SDL_MOUSEMOTION, 0)) {
        Check(SDL_FALSE, "a mouse moved");
        goto done;
    }

    Positions("1280x720 window");

    /* Every video mode the TV offers, then back */
    count = SDL_GetNumDisplayModes(0);
    for (i = 0; i < count; ++i) {
        SDL_DisplayMode mode;
        int ok;
        if (SDL_GetDisplayMode(0, i, &mode) < 0) {
            continue;
        }
        ok = SDL_SetWindowDisplayMode(window, &mode) == 0 && SDL_SetWindowFullscreen(window, SDL_WINDOW_FULLSCREEN) == 0;
        SDL_snprintf(name, sizeof(name), "fullscreen %dx%d", mode.w, mode.h);
        SDL_Log("CURSOR switching to %s: %s", name, ok ? "ok" : SDL_GetError());
        Check(ok ? SDL_TRUE : SDL_FALSE, name);
        if (ok) {
            Run(1000);
            Positions(name);
        }
    }
    /* 1280x720 fullscreen and then the 1280x720 window changes the video mode
       but not the window's size */
    for (i = 0; i < count; ++i) {
        SDL_DisplayMode mode;
        if (SDL_GetDisplayMode(0, i, &mode) == 0 && mode.w == 1280 && mode.h == 720) {
            Check(SDL_SetWindowDisplayMode(window, &mode) == 0 &&
                  SDL_SetWindowFullscreen(window, SDL_WINDOW_FULLSCREEN) == 0, "fullscreen 1280x720 again");
            Run(1000);
            Shot("fullscreen 1280x720 again", 500, 500);
        }
    }
    Check(SDL_SetWindowFullscreen(window, 0) == 0, "back to the window");
    Run(1000);
    Shot("back in the 1280x720 window", 500, 500);

    /* Unplugging the mouse */
    SDL_Log("CURSOR hold the left mouse button, and unplug the mouse while holding it");
    if (WaitFor(SDL_MOUSEBUTTONDOWN, SDL_BUTTON_LEFT)) {
        const Uint32 end = SDL_GetTicks() + WAIT_MS;
        SDL_bool released = SDL_FALSE;
        while (!released && !SDL_TICKS_PASSED(SDL_GetTicks(), end)) {
            SDL_Event event;
            while (SDL_PollEvent(&event)) {
                if (event.type == SDL_MOUSEBUTTONUP && event.button.button == SDL_BUTTON_LEFT) {
                    released = SDL_TRUE;
                }
            }
            Draw();
            if (use_framebuffer) {
                SDL_Delay(16);
            }
        }
        Check(released && !(SDL_GetMouseState(NULL, NULL) & SDL_BUTTON_LMASK), "the button was released");
        Run(1500);
        SDL_Log("CURSOR shot %d: mouse unplugged, no cursor", ++shots);
        Run(HOLD_MS);
        SDL_Log("CURSOR plug the mouse back in and move it");
        if (WaitFor(SDL_MOUSEMOTION, 0)) {
            Run(500);
            SDL_Log("CURSOR shot %d: mouse back, cursor where the lines cross", ++shots);
            Run(HOLD_MS);
        } else {
            Check(SDL_FALSE, "the mouse moved again");
        }
    } else {
        Check(SDL_FALSE, "the left button was pressed");
    }

done:
    SDL_Log("CURSOR %d failures", failures);
    SDL_Quit();
    SDL_Log("CURSOR exited cleanly");
    return 0;
}
