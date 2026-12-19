/*
  SDL_mixer:  An audio mixer library based on the SDL library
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

/* On the PS3, the decoder libraries are PRX modules (.sprx files next to the
   program) that are loaded only while something uses them, instead of being
   linked into every program.

   SDL_mixer's own decoder interfaces already load their libraries with
   SDL_LoadObject() when built with MPG123_DYNAMIC and the like, but they load
   them when the format is initialized (Mix_Init(), or the first file of that
   type) and keep them until Mix_Quit(). So the PS3 project renames each of
   those interfaces (Mix_MusicInterface_MPG123 becomes
   Mix_MusicInterface_MPG123_PRX while music_mpg123.c is compiled) and this
   file puts a wrapper in its place. The wrapper loads the real interface's
   library when a file is first opened with it, and keeps it until
   Mix_Quit() (when no music using it is left), as SDL_mixer keeps the
   libraries it loads; a game that needed a decoder once will most likely
   need it again, and loading a module takes a while. Everything else goes
   straight to the real interface.

   This way, an MP3 game doesn't load mpg123 at all unless a file needs it,
   such as an MP1, or with SPU decoding turned off (music_ps3adec.c). */

#include "SDL_filesystem.h"
#include "SDL_hints.h"
#include "SDL_loadso.h"

#include "SDL_log.h"

#include "music.h"

#ifdef __PS3__

/* SDL_mixer's hint for logging which decoders are used (from music.c) */
#define PS3PRX_HINT_DEBUG_MUSIC_INTERFACES "SDL_MIXER_DEBUG_MUSIC_INTERFACES"

typedef struct
{
    Mix_MusicInterface *wrapper;
    Mix_MusicInterface *real;
    const char *file;     /* the module, as given to SDL_LoadObject() */
    SDL_AudioSpec spec;   /* from Open() */
    SDL_bool spec_set;
    SDL_bool real_loaded; /* the module is loaded */
    SDL_bool real_opened; /* the real interface is opened with spec */
    SDL_bool kept;        /* kept loaded until Mix_Quit() */
    int users;            /* open music and chunks */
    SDL_SpinLock lock;
} PS3PRX_Decoder;

/* Checks that the module is there, and takes the real interface's functions
   for everything but loading, opening and closing */
static int PS3PRX_Load(PS3PRX_Decoder *decoder)
{
    Mix_MusicInterface saved = *decoder->wrapper;
    Mix_MusicInterface *wrapper = decoder->wrapper;
    SDL_RWops *rw;
    char *base = NULL;
    char *path;
    size_t len;

    if (decoder->file[0] != '/') {
        base = SDL_GetBasePath();
        if (!base) {
            return -1;
        }
    }
    len = (base ? SDL_strlen(base) : 0) + SDL_strlen(decoder->file) + 1;
    path = (char *)SDL_malloc(len);
    if (!path) {
        SDL_free(base);
        return SDL_OutOfMemory();
    }
    SDL_snprintf(path, len, "%s%s", base ? base : "", decoder->file);
    SDL_free(base);
    rw = SDL_RWFromFile(path, "rb");
    if (!rw) {
        Mix_SetError("Couldn't find %s", path);
        SDL_free(path);
        return -1;
    }
    SDL_RWclose(rw);
    SDL_free(path);

    *wrapper = *decoder->real;
    wrapper->tag = saved.tag;
    wrapper->api = saved.api;
    wrapper->type = saved.type;
    wrapper->loaded = saved.loaded;
    wrapper->opened = saved.opened;
    wrapper->Load = saved.Load;
    wrapper->Open = saved.Open;
    wrapper->CreateFromRW = decoder->real->CreateFromRW ? saved.CreateFromRW : NULL;
    wrapper->CreateFromFile = NULL;
    wrapper->Delete = saved.Delete;
    wrapper->Close = saved.Close;
    wrapper->Unload = saved.Unload;
    return 0;
}

static int PS3PRX_Open(PS3PRX_Decoder *decoder, const SDL_AudioSpec *spec)
{
    decoder->spec = *spec;
    decoder->spec_set = SDL_TRUE;
    return 0;
}

/* Closes and unloads the real interface; with the lock held */
static void PS3PRX_UnloadReal(PS3PRX_Decoder *decoder)
{
    Mix_MusicInterface *real = decoder->real;

    if (decoder->real_opened && real->Close) {
        real->Close();
    }
    decoder->real_opened = SDL_FALSE;
    if (real->Unload) {
        real->Unload();
    }
    decoder->real_loaded = SDL_FALSE;
    if (SDL_GetHintBoolean(PS3PRX_HINT_DEBUG_MUSIC_INTERFACES, SDL_FALSE)) {
        SDL_Log("Unloaded %s\n", decoder->file);
    }
}

/* Loads the real interface the first time, and opens it if it isn't */
static int PS3PRX_Acquire(PS3PRX_Decoder *decoder)
{
    Mix_MusicInterface *real = decoder->real;
    int result = 0;

    SDL_AtomicLock(&decoder->lock);
    if (!decoder->spec_set) {
        result = Mix_SetError("Audio device hasn't been opened");
    } else if (!decoder->real_loaded) {
        if (real->Load && real->Load() < 0) {
            result = -1;
        } else {
            decoder->real_loaded = SDL_TRUE;
            if (SDL_GetHintBoolean(PS3PRX_HINT_DEBUG_MUSIC_INTERFACES, SDL_FALSE)) {
                SDL_Log("Loaded %s\n", decoder->file);
            }
        }
    }
    if (result == 0 && !decoder->real_opened) {
        if (real->Open && real->Open(&decoder->spec) < 0) {
            result = -1;
        } else {
            decoder->real_opened = SDL_TRUE;
        }
    }
    if (result == 0) {
        ++decoder->users;
        decoder->kept = SDL_TRUE; /* again, after a Mix_Quit() */
    }
    SDL_AtomicUnlock(&decoder->lock);
    return result;
}

/* Unloads the real interface if nothing uses it and Mix_Quit() was called */
static void PS3PRX_Release(PS3PRX_Decoder *decoder)
{
    SDL_AtomicLock(&decoder->lock);
    if (decoder->users > 0 && --decoder->users == 0 && !decoder->kept && decoder->real_loaded) {
        PS3PRX_UnloadReal(decoder);
    }
    SDL_AtomicUnlock(&decoder->lock);
}

static void *PS3PRX_CreateFromRW(PS3PRX_Decoder *decoder, SDL_RWops *src, int freesrc)
{
    void *music;

    if (PS3PRX_Acquire(decoder) < 0) {
        return NULL;
    }
    music = decoder->real->CreateFromRW(src, freesrc);
    if (!music) {
        PS3PRX_Release(decoder);
    }
    return music;
}

static void PS3PRX_Delete(PS3PRX_Decoder *decoder, void *music)
{
    decoder->real->Delete(music);
    PS3PRX_Release(decoder);
}

/* Mix_CloseAudio(): the real interface is opened again with the next
   audio device's format */
static void PS3PRX_Close(PS3PRX_Decoder *decoder)
{
    SDL_AtomicLock(&decoder->lock);
    decoder->spec_set = SDL_FALSE;
    if (decoder->real_opened && decoder->real->Close) {
        decoder->real->Close();
    }
    decoder->real_opened = SDL_FALSE;
    SDL_AtomicUnlock(&decoder->lock);
}

/* Mix_Quit(): the module is unloaded now, or when the last music using it
   is freed */
static void PS3PRX_Unload(PS3PRX_Decoder *decoder)
{
    SDL_AtomicLock(&decoder->lock);
    decoder->kept = SDL_FALSE;
    if (decoder->users == 0 && decoder->real_loaded) {
        PS3PRX_UnloadReal(decoder);
    }
    SDL_AtomicUnlock(&decoder->lock);
}

/* A wrapper for the interface NAME (Mix_MusicInterface_NAME), whose real
   interface was renamed to Mix_MusicInterface_NAME_PRX, and which loads the
   module FILE */
#define PS3PRX_WRAPPER(NAME, TAG, API, TYPE, FILE)                                      \
    extern Mix_MusicInterface Mix_MusicInterface_##NAME##_PRX;                          \
    static PS3PRX_Decoder PS3PRX_##NAME;                                               \
    static int PS3PRX_##NAME##_Load(void)                                               \
    {                                                                                   \
        return PS3PRX_Load(&PS3PRX_##NAME);                                             \
    }                                                                                   \
    static int PS3PRX_##NAME##_Open(const SDL_AudioSpec *spec)                          \
    {                                                                                   \
        return PS3PRX_Open(&PS3PRX_##NAME, spec);                                       \
    }                                                                                   \
    static void *PS3PRX_##NAME##_CreateFromRW(SDL_RWops *src, int freesrc)              \
    {                                                                                   \
        return PS3PRX_CreateFromRW(&PS3PRX_##NAME, src, freesrc);                       \
    }                                                                                   \
    static void PS3PRX_##NAME##_Delete(void *music)                                     \
    {                                                                                   \
        PS3PRX_Delete(&PS3PRX_##NAME, music);                                           \
    }                                                                                   \
    static void PS3PRX_##NAME##_Close(void)                                             \
    {                                                                                   \
        PS3PRX_Close(&PS3PRX_##NAME);                                                   \
    }                                                                                   \
    static void PS3PRX_##NAME##_Unload(void)                                            \
    {                                                                                   \
        PS3PRX_Unload(&PS3PRX_##NAME);                                                  \
    }                                                                                   \
    Mix_MusicInterface Mix_MusicInterface_##NAME = {                                    \
        TAG, API, TYPE, SDL_FALSE, SDL_FALSE,                                           \
        PS3PRX_##NAME##_Load, PS3PRX_##NAME##_Open, PS3PRX_##NAME##_CreateFromRW, NULL, \
        NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,   \
        NULL, NULL, NULL, NULL, NULL,                                                   \
        PS3PRX_##NAME##_Delete, PS3PRX_##NAME##_Close, PS3PRX_##NAME##_Unload           \
    };                                                                                  \
    static PS3PRX_Decoder PS3PRX_##NAME = {                                             \
        &Mix_MusicInterface_##NAME, &Mix_MusicInterface_##NAME##_PRX, FILE              \
    };

#if defined(MUSIC_MP3_MPG123) && defined(MPG123_DYNAMIC)
PS3PRX_WRAPPER(MPG123, "MPG123", MIX_MUSIC_MPG123, MUS_MP3, MPG123_DYNAMIC)
#endif
#if defined(MUSIC_OGG) && defined(OGG_DYNAMIC)
PS3PRX_WRAPPER(OGG, "OGG", MIX_MUSIC_OGG, MUS_OGG, OGG_DYNAMIC)
#endif
#if defined(MUSIC_OPUS) && defined(OPUS_DYNAMIC)
PS3PRX_WRAPPER(Opus, "OPUS", MIX_MUSIC_OPUS, MUS_OPUS, OPUS_DYNAMIC)
#endif
#if defined(MUSIC_FLAC_LIBFLAC) && defined(FLAC_DYNAMIC)
PS3PRX_WRAPPER(FLAC, "FLAC", MIX_MUSIC_FLAC, MUS_FLAC, FLAC_DYNAMIC)
#endif
#if defined(MUSIC_MOD_MODPLUG) && defined(MODPLUG_DYNAMIC)
PS3PRX_WRAPPER(MODPLUG, "MODPLUG", MIX_MUSIC_MODPLUG, MUS_MOD, MODPLUG_DYNAMIC)
#endif

#endif /* __PS3__ */

/* vi: set ts=4 sw=4 expandtab: */
