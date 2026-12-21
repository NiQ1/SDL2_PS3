/*
  testosk: checks the PS3's and Xbox 360's on-screen keyboard, through
  SDL's text input.

  The scripted part shows and hides the keyboard: once it's up, before it's
  loaded, and showing it again while it's closing. Hiding it must discard
  the text, so no text or keys may arrive.

  Then the keyboard is opened for typing, up to 3 times: the text typed
  is logged, then Return, or Escape when it's canceled. Pass "quitopen" to
  quit with the keyboard still open at the end, and "notype" to skip the
  typing. Without arguments (the Xbox 360), they're read from testosk.txt
  next to the program.

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely.
*/
#include "SDL.h"

static SDL_Renderer *renderer;
static int failures = 0;
static int text_events = 0;
static int returns = 0;
static int escapes = 0;
static Uint8 shade = 40;

static void Check(SDL_bool ok, const char *what)
{
    SDL_Log("OSK %s %s", ok ? "ok    " : "FAILED", what);
    if (!ok) {
        ++failures;
    }
}

/* Renders and handles events for ms milliseconds; the dialog is drawn over
   the game's frames, so the game has to keep presenting them */
static SDL_bool Run(Uint32 ms, SDL_bool until_done)
{
    const Uint32 end = SDL_GetTicks() + ms;
    SDL_Event event;

    while (!SDL_TICKS_PASSED(SDL_GetTicks(), end)) {
        while (SDL_PollEvent(&event)) {
            switch (event.type) {
            case SDL_QUIT:
                return SDL_FALSE;
            case SDL_TEXTINPUT:
                ++text_events;
                SDL_Log("OSK text: '%s'", event.text.text);
                shade = (Uint8)(shade + 40);
                break;
            case SDL_KEYDOWN:
                if (event.key.keysym.scancode == SDL_SCANCODE_RETURN) {
                    ++returns;
                    SDL_Log("OSK key: Return");
                    if (until_done) {
                        return SDL_TRUE;
                    }
                } else if (event.key.keysym.scancode == SDL_SCANCODE_ESCAPE) {
                    ++escapes;
                    SDL_Log("OSK key: Escape");
                    if (until_done) {
                        return SDL_TRUE;
                    }
                }
                break;
            default:
                break;
            }
        }
        SDL_SetRenderDrawColor(renderer, 20, shade, 80, 255);
        SDL_RenderClear(renderer);
        SDL_RenderPresent(renderer);
    }
    return SDL_TRUE;
}

/* The arguments from testosk.txt next to the program, separated by spaces */
static int ReadArguments(char *argv[], int max)
{
    static char line[256];
    char *base = SDL_GetBasePath();
    char *path = NULL;
    SDL_RWops *file;
    size_t len = 0;
    int argc = 1;
    char *p;

    if (base) {
        SDL_asprintf(&path, "%stestosk.txt", base);
        SDL_free(base);
    }
    file = path ? SDL_RWFromFile(path, "rb") : NULL;
    SDL_free(path);
    if (file) {
        len = SDL_RWread(file, line, 1, sizeof(line) - 1);
        SDL_RWclose(file);
    }
    line[len] = '\0';
    for (p = line; *p && argc < max;) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
            *p++ = '\0';
        }
        if (*p) {
            argv[argc++] = p;
            while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
                ++p;
            }
            if (*p) {
                *p++ = '\0';
            }
        }
    }
    return argc;
}

int main(int argc, char *argv[])
{
    char *file_argv[4] = { "testosk" };
    SDL_Window *window;
    SDL_bool quit_open = SDL_FALSE;
    SDL_bool type = SDL_TRUE;
    int i;

    if (argc < 2) {
        argc = ReadArguments(file_argv, SDL_arraysize(file_argv));
        argv = file_argv;
    }
    for (i = 1; i < argc; ++i) {
        if (SDL_strcmp(argv[i], "quitopen") == 0) {
            quit_open = SDL_TRUE;
        } else if (SDL_strcmp(argv[i], "notype") == 0) {
            type = SDL_FALSE;
        }
    }

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER) < 0) {
        SDL_Log("OSK SDL_Init failed: %s", SDL_GetError());
        return 1;
    }
    window = SDL_CreateWindow("testosk", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1280, 720, 0);
    renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_PRESENTVSYNC);
    SDL_StopTextInput();
    Run(500, SDL_FALSE);

    Check(SDL_HasScreenKeyboardSupport(), "SDL_HasScreenKeyboardSupport");
    Check(!SDL_IsScreenKeyboardShown(window), "not shown at first");

    /* Shown, then hidden once it's up */
    SDL_StartTextInput();
    Check(SDL_IsScreenKeyboardShown(window), "shown");
    Run(2000, SDL_FALSE);
    SDL_StopTextInput();
    Check(!SDL_IsScreenKeyboardShown(window), "hidden");
    Run(1500, SDL_FALSE);

    /* Hidden before it's loaded */
    SDL_StartTextInput();
    SDL_StopTextInput();
    Check(!SDL_IsScreenKeyboardShown(window), "hidden before it's loaded");
    Run(1500, SDL_FALSE);

    /* Shown again while it's closing */
    SDL_StartTextInput();
    Run(1500, SDL_FALSE);
    SDL_StopTextInput();
    SDL_StartTextInput();
    Check(SDL_IsScreenKeyboardShown(window), "shown again while closing");
    Run(2000, SDL_FALSE);
    Check(SDL_IsScreenKeyboardShown(window), "still shown after it reopened");
    SDL_StopTextInput();
    Run(1500, SDL_FALSE);

    Check(text_events == 0 && returns == 0 && escapes == 0, "hiding sends no text or keys");
    SDL_Log("OSK scripted part: %d failures", failures);

    /* Typing */
    for (i = 0; type && i < 3; ++i) {
        const int before = returns + escapes;
        SDL_Log("OSK type something, or cancel (%d of 3)", i + 1);
        /* The default prompt, a custom one, then none */
        SDL_SetHint(SDL_HINT_SCREEN_KEYBOARD_PROMPT, i == 0 ? NULL : (i == 1 ? "What's your name?" : ""));
        SDL_StartTextInput();
        if (!Run(30 * 60 * 1000, SDL_TRUE)) {
            break;
        }
        if (returns + escapes == before) {
            SDL_Log("OSK nothing typed in time");
            break;
        }
        Check(!SDL_IsScreenKeyboardShown(window), "not shown after it's done");
        SDL_StopTextInput();
        Run(500, SDL_FALSE);
    }

    if (quit_open) {
        SDL_Log("OSK quitting with the keyboard open");
        SDL_StartTextInput();
        Run(2000, SDL_FALSE);
    }

    SDL_Log("OSK %d failures", failures);
    SDL_Log("OSK done");
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    SDL_Log("OSK exited cleanly");
    return 0;
}
