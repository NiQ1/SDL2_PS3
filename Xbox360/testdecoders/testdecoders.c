/*
  testdecoders: checks SDL_mixer's decoder DLLs on the Xbox 360
  Copyright (C) 1997-2025 Sam Lantinga <slouken@libsdl.org>

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely, subject to the following restrictions:

  1. The origin of this software must not be misrepresented; you must not
     claim that you wrote the original software. If you use this software
     in a product, an acknowledgment in the product documentation would be
     appreciated but is not required.
  2. Altered source versions must be plainly marked as such, and must not be
     misrepresented as being the original software.
  3. This notice may not be removed or altered from any source distribution.
*/

/* Plays a little of each kind of music SDL_mixer decodes with a DLL (MP3,
   Ogg Vorbis, Opus, FLAC and MOD), seeks in it, and checks that each DLL is
   loaded on first use, stays loaded after the music is freed, and is
   unloaded by Mix_Quit(). Then checks that SDL_LoadObject() fails cleanly
   for files that aren't decoder DLLs. The files are in game:\. */

#include <xtl.h>

#include "SDL.h"
#include "SDL_mixer.h"

static const struct
{
    const char *file;
    const char *dll;
} tests[] = {
    { "music.mp3", "mpg123.xex" },
    { "music.ogg", "vorbis.xex" },
    { "music.opus", "opus.xex" },
    { "music.flac", "flac.xex" },
    { "m_4ch.mod", "modplug.xex" },
};

static int failures;
static volatile Sint32 peak;

static void Check(SDL_bool ok, const char *what)
{
    SDL_Log("%s: %s", ok ? "PASS" : "FAIL", what);
    if (!ok) {
        ++failures;
    }
}

static SDL_bool IsLoaded(const char *dll)
{
    return GetModuleHandleA(dll) != NULL;
}

static void SDLCALL PostMix(void *udata, Uint8 *stream, int len)
{
    const Sint16 *samples = (const Sint16 *)stream;
    int i, n = len / 2;
    Sint32 p = peak;

    (void)udata;
    for (i = 0; i < n; ++i) {
        Sint32 v = samples[i] < 0 ? -samples[i] : samples[i];
        if (v > p) {
            p = v;
        }
    }
    peak = p;
}

static void TestMusic(const char *file, const char *dll, SDL_bool loaded)
{
    char path[64], what[128];
    Mix_Music *music;
    double duration, position;

    SDL_snprintf(what, sizeof(what), "%s %sloaded before %s", dll, loaded ? "" : "not ", file);
    Check(IsLoaded(dll) == loaded, what);

    SDL_snprintf(path, sizeof(path), "game:\\%s", file);
    music = Mix_LoadMUS(path);
    SDL_snprintf(what, sizeof(what), "load %s%s%s", file, music ? "" : ": ", music ? "" : Mix_GetError());
    Check(music != NULL, what);
    if (!music) {
        return;
    }
    SDL_snprintf(what, sizeof(what), "%s loaded", dll);
    Check(IsLoaded(dll), what);

    duration = Mix_MusicDuration(music);
    SDL_Log("%s: type %d, duration %.3f", file, (int)Mix_GetMusicType(music), duration);

    peak = 0;
    Check(Mix_PlayMusic(music, 0) == 0, "play");
    SDL_Delay(2000);
    SDL_snprintf(what, sizeof(what), "%s plays (peak %d)", file, (int)peak);
    Check(Mix_PlayingMusic() && peak > 1000, what);

    peak = 0;
    Check(Mix_SetMusicPosition(10.0) == 0, "seek to 10 s");
    SDL_Delay(1000);
    position = Mix_GetMusicPosition(music);
    SDL_snprintf(what, sizeof(what), "%s position after seek %.3f (peak %d)", file, position, (int)peak);
    /* MOD positions are in pattern orders (Mix_GetMusicPosition() gives -1) */
    if (Mix_GetMusicType(music) == MUS_MOD) {
        Check(Mix_PlayingMusic() && peak > 1000, what);
    } else {
        Check(Mix_PlayingMusic() && peak > 1000 && position >= 10.5 && position <= 11.8, what);
    }

    Mix_HaltMusic();
    Mix_FreeMusic(music);
    SDL_snprintf(what, sizeof(what), "%s still loaded after free", dll);
    Check(IsLoaded(dll), what);
}

static void WriteTestFile(const char *name, const void *data, size_t size)
{
    SDL_RWops *rw = SDL_RWFromFile(name, "wb");

    if (rw) {
        if (size) {
            SDL_RWwrite(rw, data, size, 1);
        }
        SDL_RWclose(rw);
    }
}

static void TestBadObject(const char *name, const char *how)
{
    char what[256];
    void *object = SDL_LoadObject(name);

    SDL_snprintf(what, sizeof(what), "%s (%s) fails: %s", name, how, object ? "loaded" : SDL_GetError());
    Check(object == NULL, what);
    if (object) {
        SDL_UnloadObject(object);
    }
}

int main(int argc, char *argv[])
{
    Uint8 junk[4096];
    void *object;
    size_t i;

    (void)argc;
    (void)argv;

    if (SDL_Init(SDL_INIT_AUDIO) < 0) {
        SDL_Log("SDL_Init: %s", SDL_GetError());
        return 1;
    }
    if (Mix_OpenAudio(44100, AUDIO_S16SYS, 2, 2048) < 0) {
        SDL_Log("Mix_OpenAudio: %s", Mix_GetError());
        return 1;
    }
    Mix_SetPostMix(PostMix, NULL);

    for (i = 0; i < SDL_arraysize(tests); ++i) {
        TestMusic(tests[i].file, tests[i].dll, SDL_FALSE);
    }

    /* Load one again: the DLL is still there */
    TestMusic(tests[0].file, tests[0].dll, SDL_TRUE);

    Mix_CloseAudio();
    Mix_Quit();
    for (i = 0; i < SDL_arraysize(tests); ++i) {
        char what[64];
        SDL_snprintf(what, sizeof(what), "%s unloaded by Mix_Quit()", tests[i].dll);
        Check(!IsLoaded(tests[i].dll), what);
    }

    /* SDL_LoadObject() by hand */
    object = SDL_LoadObject("flac.xex");
    Check(object && SDL_LoadFunction(object, "FLAC__stream_decoder_new") != NULL, "load flac.xex by hand");
    if (object) {
        Check(SDL_LoadFunction(object, "no_such_function") == NULL, "unknown function not found");
        SDL_UnloadObject(object);
    }
    Check(!IsLoaded("flac.xex"), "flac.xex unloaded");

    TestBadObject("missing.xex", "no such file");
    WriteTestFile("game:\\empty.xex", NULL, 0);
    TestBadObject("empty.xex", "empty file");
    for (i = 0; i < sizeof(junk); ++i) {
        junk[i] = (Uint8)(i * 131 + 7);
    }
    WriteTestFile("game:\\junk.xex", junk, sizeof(junk));
    TestBadObject("junk.xex", "not an executable");

    SDL_Log("testdecoders: %d failures", failures);
    SDL_Quit();
    return 0;
}

/* vi: set ts=4 sw=4 expandtab: */
