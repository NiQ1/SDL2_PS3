/*
  testmsgbox: checks message boxes on the PS3.

  The boxes say which button to press. They're shown before video is
  initialized (on a black screen), with their dark background, then with
  SDL_HINT_PS3_MESSAGEBOX_TRANSPARENT over a renderer's frame, over a
  window framebuffer, and after video is quit and initialized again, which
  also checks that video can be initialized again.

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
    SDL_Log("MSGBOX %s %s", ok ? "ok    " : "FAILED", what);
    if (!ok) {
        ++failures;
    }
}

/* A message box with a Yes and a No button, by their flags rather than
   their order, as SDL's desktop examples have them */
static int YesNo(const char *title, const char *message, Uint32 flags)
{
    const SDL_MessageBoxButtonData buttons[] = {
        { SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 20, "No" },
        { SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 10, "Yes" },
    };
    SDL_MessageBoxData data;
    int button = -100;

    SDL_zero(data);
    data.flags = flags;
    data.title = title;
    data.message = message;
    data.numbuttons = SDL_arraysize(buttons);
    data.buttons = buttons;
    if (SDL_ShowMessageBox(&data, &button) < 0) {
        SDL_Log("MSGBOX SDL_ShowMessageBox failed: %s", SDL_GetError());
        return -100;
    }
    SDL_Log("MSGBOX button %d", button);
    return button;
}

static void Draw(SDL_Renderer *renderer, int frames, Uint8 r, Uint8 g, Uint8 b)
{
    int i;
    for (i = 0; i < frames; ++i) {
        SDL_SetRenderDrawColor(renderer, r, g, b, 255);
        SDL_RenderClear(renderer);
        SDL_RenderPresent(renderer);
    }
}

int main(int argc, char *argv[])
{
    const SDL_MessageBoxButtonData three[] = {
        { 0, 1, "One" }, { 0, 2, "Two" }, { 0, 3, "Three" }
    };
    SDL_MessageBoxData data;
    SDL_Window *window;
    SDL_Renderer *renderer;
    SDL_Surface *surface;
    int button;

    (void)argc;
    (void)argv;

    /* Before video: a black screen */
    Check(SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, "Before video",
                                   "This box is on a black screen. Press OK.", NULL) == 0,
          "message box before video");

    Check(YesNo("Before video", "Press Yes.", 0) == 10, "Yes before video");

    if (SDL_Init(SDL_INIT_VIDEO) < 0) {
        SDL_Log("MSGBOX SDL_Init failed: %s", SDL_GetError());
        return 1;
    }
    window = SDL_CreateWindow("testmsgbox", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1280, 720, 0);
    renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_PRESENTVSYNC);
    Draw(renderer, 30, 230, 110, 20);

    /* Darkened by default */
    Check(YesNo("Dark background", "Is the game's orange screen behind this box, darkened?\nPress Yes or No.", 0) == 10,
          "dark background by default");

    /* Over the renderer's frame */
    SDL_SetHint(SDL_HINT_PS3_MESSAGEBOX_TRANSPARENT, "1");
    Check(YesNo("Renderer", "Is the game's orange screen behind this box?\nPress Yes or No.", 0) == 10,
          "orange frame behind the box");
    Check(YesNo("Back", "Press Circle (Back) to close this box.", 0) == 20,
          "Back picks the Escape button");
    Check(YesNo("Error", "This one is an error, with its sound. Press No.", SDL_MESSAGEBOX_ERROR) == 20,
          "No in an error box");

    SDL_zero(data);
    data.title = "Three";
    data.message = "Not shown";
    data.numbuttons = 3;
    data.buttons = three;
    button = -100;
    Check(SDL_ShowMessageBox(&data, &button) < 0, "3 buttons are refused");
    SDL_Log("MSGBOX (%s)", SDL_GetError());

    /* The renderer goes on after the boxes */
    Draw(renderer, 60, 20, 110, 230);
    Check(YesNo("Renderer", "Is the screen behind this box blue now?\nPress Yes or No.", 0) == 10,
          "the renderer went on after a box");

    /* Over a window framebuffer */
    SDL_DestroyRenderer(renderer);
    surface = SDL_GetWindowSurface(window);
    SDL_FillRect(surface, NULL, SDL_MapRGB(surface->format, 30, 200, 60));
    SDL_UpdateWindowSurface(window);
    Check(YesNo("Framebuffer", "Is the screen behind this box green?\nPress Yes or No.", 0) == 10,
          "green framebuffer behind the box");
    SDL_DestroyWindow(window);

    /* Video again */
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    Check(SDL_InitSubSystem(SDL_INIT_VIDEO) == 0, "video initialized again");
    window = SDL_CreateWindow("testmsgbox", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1280, 720, 0);
    renderer = window ? SDL_CreateRenderer(window, -1, SDL_RENDERER_PRESENTVSYNC) : NULL;
    Check(renderer != NULL, "renderer after video was initialized again");
    if (renderer) {
        Draw(renderer, 30, 160, 40, 200);
        Check(YesNo("Video again", "Is the screen behind this box purple?\nPress Yes or No.", 0) == 10,
              "purple frame after video was initialized again");
    }

    SDL_Log("MSGBOX %d failures", failures);
    SDL_Log("MSGBOX done");
    SDL_Quit();
    SDL_Log("MSGBOX exited cleanly");
    return 0;
}
