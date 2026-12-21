/*
  testmodplug: checks that libmodplug reads MOD, XM and IT files right on a
  big-endian console.

  Each song is rendered with libmodplug directly, with the settings
  SDL_mixer uses (44.1 kHz, 16 bit stereo, FIR resampling, oversampling),
  and a checksum of each second of the output is logged. The same program
  built for Windows (where libmodplug has always worked) gives the
  reference checksums. SDL_mixer then loads each song and plays a few
  seconds of it.

  The songs go next to the program (on the PS3, in testmodplug/ in the
  ps3run home directory; PS3/testmodplug builds it). Song names as arguments, or in a
  songs.txt next to it, one per line, render only those, without
  SDL_mixer. TESTMODPLUG_NO_MIXER builds it without
  SDL_mixer.

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely.
*/
#include "SDL.h"
#include "modplug.h"
#ifndef TESTMODPLUG_NO_MIXER
#include "SDL_mixer.h"
#endif

#define RATE    44100
#define SECONDS 20
#define CHUNK   4096 /* bytes per ModPlug_Read(), as SDL_mixer reads */

static const char *songs[] = {
    "m_4ch.mod", "m_8ch.mod", "m_16ch.mod", "m_32ch.mod", "m_xm.xm", "m_it.it"
};

static int failures = 0;

static char *SongPath(const char *name)
{
    char *path = NULL;
#ifdef __XBOX360__
    SDL_asprintf(&path, "game:\\%s", name);
#elif defined(__PS3__)
    SDL_asprintf(&path, "/app_home/testmodplug/%s", name);
#else
    char *base = SDL_GetBasePath();
    SDL_asprintf(&path, "%s%s", base ? base : "", name);
    SDL_free(base);
#endif
    return path;
}

/* FNV-1a over the samples as little-endian bytes, so that both byte orders
   give the same checksum for the same samples */
static Uint32 Hash(Uint32 hash, const Sint16 *samples, int count)
{
    int i;

    for (i = 0; i < count; ++i) {
        Uint16 value = (Uint16)samples[i];
        hash = (hash ^ (value & 0xFF)) * 16777619u;
        hash = (hash ^ (value >> 8)) * 16777619u;
    }
    return hash;
}

static void RenderSong(const char *name)
{
    char *path = SongPath(name);
    size_t size = 0;
    void *data = SDL_LoadFile(path, &size);
    ModPlug_Settings settings;
    ModPlugFile *file;
    Sint16 *buffer;
    Uint32 hash = 2166136261u, total_hash = 2166136261u;
    int second, filled = 0, got;
    double sum = 0.0;
    int peak = 0;
    Sint64 samples = 0;

    SDL_free(path);
    if (!data) {
        SDL_Log("MODPLUG FAILED %s: can't read it: %s", name, SDL_GetError());
        ++failures;
        return;
    }

    SDL_zero(settings);
    ModPlug_GetSettings(&settings);
    settings.mFlags = MODPLUG_ENABLE_OVERSAMPLING;
    settings.mChannels = 2;
    settings.mBits = 16;
    settings.mFrequency = RATE;
    settings.mResamplingMode = MODPLUG_RESAMPLE_FIR;
    settings.mReverbDepth = 0;
    settings.mReverbDelay = 100;
    settings.mBassAmount = 0;
    settings.mBassRange = 50;
    settings.mSurroundDepth = 0;
    settings.mSurroundDelay = 10;
    settings.mLoopCount = -1;
    ModPlug_SetSettings(&settings);

    file = ModPlug_Load(data, (int)size);
    SDL_free(data);
    if (!file) {
        SDL_Log("MODPLUG FAILED %s: ModPlug_Load failed", name);
        ++failures;
        return;
    }
    SDL_Log("MODPLUG %s: \"%s\", %d channels, %d instruments, %d samples, %d patterns, %d ms",
            name, ModPlug_GetName(file), ModPlug_NumChannels(file), ModPlug_NumInstruments(file),
            ModPlug_NumSamples(file), ModPlug_NumPatterns(file), ModPlug_GetLength(file));

    /* One second at a time, read in SDL_mixer's chunks */
    buffer = (Sint16 *)SDL_malloc(RATE * 4 + CHUNK);
    for (second = 0; second < SECONDS; ++second) {
        int i;

        while (filled < RATE * 4) {
            got = ModPlug_Read(file, (Uint8 *)buffer + filled, CHUNK);
            if (got <= 0) {
                break;
            }
            filled += got;
        }
        if (filled < RATE * 4) {
            SDL_Log("MODPLUG FAILED %s: the song ended at second %d", name, second);
            ++failures;
            break;
        }
        hash = Hash(2166136261u, buffer, RATE * 2);
        total_hash = Hash(total_hash, buffer, RATE * 2);
        for (i = 0; i < RATE * 2; ++i) {
            int value = buffer[i] < 0 ? -buffer[i] : buffer[i];
            if (value > peak) {
                peak = value;
            }
            sum += (double)buffer[i] * buffer[i];
        }
        samples += RATE * 2;
        SDL_Log("MODPLUG %s second %2d %08x", name, second, (unsigned int)hash);
        /* Keep what was read past the second */
        filled -= RATE * 4;
        SDL_memmove(buffer, (Uint8 *)buffer + RATE * 4, filled);
    }
    SDL_free(buffer);
    ModPlug_Unload(file);
    SDL_Log("MODPLUG %s total %08x peak %d rms %.1f", name, (unsigned int)total_hash, peak,
            samples ? SDL_sqrt(sum / (double)samples) : 0.0);
    if (peak == 0) {
        SDL_Log("MODPLUG FAILED %s: silent", name);
        ++failures;
    }
}

#ifndef TESTMODPLUG_NO_MIXER
static void PlaySongs(void)
{
    int i;

    if (Mix_Init(MIX_INIT_MOD) != MIX_INIT_MOD) {
        SDL_Log("MODPLUG FAILED Mix_Init: %s", Mix_GetError());
        ++failures;
    }
    if (Mix_OpenAudio(48000, AUDIO_S16SYS, 2, 2048) < 0) {
        SDL_Log("MODPLUG FAILED Mix_OpenAudio: %s", Mix_GetError());
        ++failures;
        return;
    }
    for (i = 0; i < (int)SDL_arraysize(songs); ++i) {
        char *path = SongPath(songs[i]);
        Mix_Music *music = Mix_LoadMUS(path);

        SDL_free(path);
        if (!music) {
            SDL_Log("MODPLUG FAILED Mix_LoadMUS %s: %s", songs[i], Mix_GetError());
            ++failures;
            continue;
        }
        SDL_Log("MODPLUG Mix_LoadMUS %s: type %d, playing 4 seconds", songs[i], (int)Mix_GetMusicType(music));
        Mix_PlayMusic(music, 0);
        SDL_Delay(4000);
        Mix_HaltMusic();
        Mix_FreeMusic(music);
    }
    Mix_CloseAudio();
    Mix_Quit();
}
#endif

int main(int argc, char *argv[])
{
    char *list_path, *list;
    int i;

    if (SDL_Init(SDL_INIT_AUDIO) < 0) {
        SDL_Log("MODPLUG SDL_Init failed: %s", SDL_GetError());
        return 1;
    }
    list_path = SongPath("songs.txt");
    list = (char *)SDL_LoadFile(list_path, NULL);
    SDL_free(list_path);
    if (argc > 1) {
        /* Only render the songs given */
        for (i = 1; i < argc; ++i) {
            RenderSong(argv[i]);
        }
    } else if (list) {
        /* Or the songs in songs.txt, one per line, where there are no
           arguments (the Xbox 360) */
        char *line = list;
        while (*line) {
            char *end = line;
            char next;
            while (*end && *end != '\r' && *end != '\n') {
                ++end;
            }
            next = *end;
            *end = '\0';
            if (*line) {
                RenderSong(line);
            }
            line = next ? end + 1 : end;
        }
    } else {
        for (i = 0; i < (int)SDL_arraysize(songs); ++i) {
            RenderSong(songs[i]);
        }
#ifndef TESTMODPLUG_NO_MIXER
        PlaySongs();
#endif
    }
    SDL_free(list);
    SDL_Log("MODPLUG %d failed", failures);
    SDL_Quit();
    return failures;
}
