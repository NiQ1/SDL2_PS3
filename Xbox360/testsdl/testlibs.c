/*
  Copyright (C) 1997-2025 Sam Lantinga <slouken@libsdl.org>

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely.
*/

/* Checks that SDL_image, SDL_mixer, SDL_ttf and SDL_net and all their
   dependency libraries link and initialize. The test files are optional:
   put test.png, test.ogg and test.ttf next to the executable to try them. */

#include "SDL.h"
#include "SDL_image.h"
#include "SDL_mixer.h"
#include "SDL_ttf.h"
#include "SDL_net.h"

#if defined(__XBOX360__)
#define TEST_PATH "game:\\"
#else
#define TEST_PATH "/app_home/"
#endif

static void LogVersion(const char *name, const SDL_version *v)
{
    SDL_Log("%s %d.%d.%d", name, v->major, v->minor, v->patch);
}

void TestSatelliteLibraries(void)
{
    SDL_Surface *surface;
    Mix_Music *music;
    TTF_Font *font;
    IPaddress address;
    int flags;

    /* SDL_image */
    LogVersion("SDL_image", IMG_Linked_Version());
    flags = IMG_Init(IMG_INIT_JPG | IMG_INIT_PNG | IMG_INIT_TIF);
    SDL_Log("IMG_Init: 0x%x", flags);
    surface = IMG_Load(TEST_PATH "test.png");
    if (surface) {
        SDL_Log("Loaded test.png: %dx%d", surface->w, surface->h);
        SDL_FreeSurface(surface);
    } else {
        SDL_Log("IMG_Load: %s", IMG_GetError());
    }
    IMG_Quit();

    /* SDL_mixer: loading music references every enabled decoder */
    LogVersion("SDL_mixer", Mix_Linked_Version());
    flags = Mix_Init(MIX_INIT_FLAC | MIX_INIT_MOD | MIX_INIT_MP3 | MIX_INIT_OGG | MIX_INIT_MID | MIX_INIT_OPUS);
    SDL_Log("Mix_Init: 0x%x", flags);
    if (Mix_OpenAudio(MIX_DEFAULT_FREQUENCY, MIX_DEFAULT_FORMAT, 2, 2048) == 0) {
        int i;
        for (i = 0; i < Mix_GetNumMusicDecoders(); ++i) {
            SDL_Log("Music decoder: %s", Mix_GetMusicDecoder(i));
        }
        music = Mix_LoadMUS(TEST_PATH "test.ogg");
        if (music) {
            SDL_Log("Loaded test.ogg");
            Mix_FreeMusic(music);
        } else {
            SDL_Log("Mix_LoadMUS: %s", Mix_GetError());
        }
        Mix_CloseAudio();
    } else {
        SDL_Log("Mix_OpenAudio: %s", Mix_GetError());
    }
    Mix_Quit();

    /* SDL_ttf */
    LogVersion("SDL_ttf", TTF_Linked_Version());
    if (TTF_Init() == 0) {
        font = TTF_OpenFont(TEST_PATH "test.ttf", 24);
        if (font) {
            SDL_Color white = { 255, 255, 255, 255 };
            SDL_Surface *text = TTF_RenderUTF8_Blended(font, "Hello", white);
            SDL_Log("Rendered text: %dx%d", text ? text->w : 0, text ? text->h : 0);
            /* Declared without SDLCALL, so the shared library's export list
               must pick them up some other way */
            SDL_Log("Kerning of AV: %d, SDF: %d",
                    TTF_GetFontKerningSizeGlyphs32(font, 'A', 'V'), (int)TTF_GetFontSDF(font));
            SDL_FreeSurface(text);
            TTF_CloseFont(font);
        } else {
            SDL_Log("TTF_OpenFont: %s", TTF_GetError());
        }
        TTF_Quit();
    } else {
        SDL_Log("TTF_Init: %s", TTF_GetError());
    }

    /* SDL_net */
    LogVersion("SDL_net", SDLNet_Linked_Version());
    if (SDLNet_Init() == 0) {
        if (SDLNet_ResolveHost(&address, "127.0.0.1", 80) == 0) {
            SDL_Log("Resolved 127.0.0.1: %s", SDLNet_ResolveIP(&address));
        }
        SDLNet_Quit();
    } else {
        SDL_Log("SDLNet_Init: %s", SDLNet_GetError());
    }
}
