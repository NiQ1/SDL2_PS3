/*
  testfs: checks SDL_GetBasePath() and SDL_GetPrefPath() on the PS3.

  The base path must hold the program itself. The pref path must be
  writable; the test reads what the previous run wrote there, counting the
  runs, so running it twice shows that the game data stays.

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
    SDL_Log("FS %s %s", ok ? "ok    " : "FAILED", what);
    if (!ok) {
        ++failures;
    }
}

int main(int argc, char *argv[])
{
    char *base, *pref, *pref2, *path;
    SDL_RWops *rw;
    int runs = 0;
    int i;

    /* NAME=value arguments set hints, such as SDL_PS3_GAMEDATA */
    for (i = 1; i < argc; ++i) {
        char *value = SDL_strchr(argv[i], '=');
        if (value) {
            *value++ = '\0';
            SDL_SetHint(argv[i], value);
            SDL_Log("FS hint %s=%s", argv[i], value);
        }
    }
    if (SDL_Init(0) < 0) {
        SDL_Log("FS SDL_Init failed: %s", SDL_GetError());
        return 1;
    }
    SDL_Log("FS argv[0] is %s", argv[0]);

    base = SDL_GetBasePath();
    SDL_Log("FS base path: %s", base ? base : SDL_GetError());
    Check(base != NULL, "SDL_GetBasePath");
    if (base) {
        SDL_asprintf(&path, "%stestfs.self", base);
        rw = SDL_RWFromFile(path, "rb");
        Check(rw != NULL, "the program is in the base path");
        if (rw) {
            SDL_RWclose(rw);
        }
        SDL_free(path);
        SDL_free(base);
    }

    pref = SDL_GetPrefPath("SDL Test", "testfs");
    SDL_Log("FS pref path: %s", pref ? pref : SDL_GetError());
    Check(pref != NULL, "SDL_GetPrefPath");
    pref2 = SDL_GetPrefPath("SDL Test", "testfs");
    Check(pref && pref2 && SDL_strcmp(pref, pref2) == 0, "SDL_GetPrefPath again gives the same path");
    SDL_free(pref2);
    pref2 = SDL_GetPrefPath(NULL, "testfs2");
    SDL_Log("FS pref path without org: %s", pref2 ? pref2 : SDL_GetError());
    Check(pref2 != NULL, "SDL_GetPrefPath without org");
    SDL_free(pref2);

    if (pref) {
        SDL_asprintf(&path, "%sruns.txt", pref);
        rw = SDL_RWFromFile(path, "rb");
        if (rw) {
            char text[32] = "";
            SDL_RWread(rw, text, 1, sizeof(text) - 1);
            SDL_RWclose(rw);
            runs = SDL_atoi(text);
        }
        SDL_Log("FS earlier runs: %d", runs);

        rw = SDL_RWFromFile(path, "wb");
        Check(rw != NULL, "write a file in the pref path");
        if (rw) {
            char text[32];
            const size_t len = (size_t)SDL_snprintf(text, sizeof(text), "%d", runs + 1);
            Check(SDL_RWwrite(rw, text, 1, len) == len, "write its contents");
            SDL_RWclose(rw);
        }
        rw = SDL_RWFromFile(path, "rb");
        Check(rw != NULL, "read it back");
        if (rw) {
            char text[32] = "";
            SDL_RWread(rw, text, 1, sizeof(text) - 1);
            SDL_RWclose(rw);
            Check(SDL_atoi(text) == runs + 1, "its contents");
        }
        SDL_free(path);
        SDL_free(pref);
    }

    SDL_Log("FS %d failures", failures);
    SDL_Log("FS done");
    SDL_Quit();
    return 0;
}
