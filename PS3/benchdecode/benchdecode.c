/*
  Music decoding CPU benchmark for the console ports of SDL_mixer.

  Times, in milliseconds of CPU per second of audio, how long SDL_mixer's
  decoders take to decode test clips into the mixer's format, the way it
  decodes music while playing. Mix_LoadWAV() decodes a whole clip through
  the same decoders, a mixer block at a time. The clips are read into memory
  first, so file access isn't timed.

  The clips (30 seconds of stereo tones and noise at 48 kHz, plus two at
  44.1 kHz, and generated 4 and 8 channel MODs) are made on the host and go
  in benchdecode/ next to the program. Needs no input and quits when done;
  results go to the log.

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from the
  use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely.
*/
#include "SDL.h"
#include "SDL_mixer.h"
#include "opusfile.h"

#define MIX_FREQ   48000
#define MIX_FORMAT AUDIO_S16SYS /* SDL_mixer's default */
#define ROUNDS     2            /* each clip is decoded this many times */

#ifdef __PS3__
#define CLIP_DIR "/app_home/benchdecode/"
#else
#define CLIP_DIR "benchdecode/"
#endif

static void *ReadClip(const char *name, size_t *size)
{
    char path[256];

    SDL_snprintf(path, sizeof(path), "%s%s", CLIP_DIR, name);
    return SDL_LoadFile(path, size);
}

static void RunClip(const char *name, const char *what)
{
    size_t size;
    void *data = ReadClip(name, &size);
    double best = 0.0, seconds = 0.0;
    int round;

    if (!data) {
        SDL_Log("DECODE %s: %s", name, SDL_GetError());
        return;
    }
    for (round = 0; round < ROUNDS; ++round) {
        const Uint64 start = SDL_GetPerformanceCounter();
        Mix_Chunk *chunk = Mix_LoadWAV_RW(SDL_RWFromConstMem(data, (int)size), 1);
        const double ms = (double)(SDL_GetPerformanceCounter() - start) * 1000.0 / (double)SDL_GetPerformanceFrequency();

        if (!chunk) {
            SDL_Log("DECODE %s: %s", name, Mix_GetError());
            break;
        }
        seconds = (double)chunk->alen / (MIX_FREQ * 2 * 2);
        if (round == 0 || ms < best) {
            best = ms;
        }
        Mix_FreeChunk(chunk);
    }
    if (seconds <= 0.0) {
        SDL_Log("DECODE %-12s %-38s decoded no audio (%s)", name, what, Mix_GetError());
    } else {
        SDL_Log("DECODE %-12s %-38s %6.2f ms per second of audio (%5.2f%% of a PPU thread), %.1f s, %u KB",
                name, what, best / seconds, best / seconds / 10.0, seconds, (unsigned int)(size / 1024));
    }
    SDL_free(data);
}

/* Splits the cost of Opus playback: libopus itself (timed inside opusfile's
   decode callback), opusfile's float output, and its 16-bit output with and
   without dithering. */
static Uint64 opus_decode_ticks;

static int TimedOpusDecode(void *ctx, OpusMSDecoder *decoder, void *pcm, const ogg_packet *op,
                           int nsamples, int nchannels, int format, int li)
{
    const Uint64 start = SDL_GetPerformanceCounter();
    int ret;

    (void)ctx;
    (void)nchannels;
    (void)li;
    if (format == OP_DEC_FORMAT_FLOAT) {
        ret = opus_multistream_decode_float(decoder, op->packet, op->bytes, (float *)pcm, nsamples, 0);
    } else {
        ret = opus_multistream_decode(decoder, op->packet, op->bytes, (opus_int16 *)pcm, nsamples, 0);
    }
    opus_decode_ticks += SDL_GetPerformanceCounter() - start;
    return ret < 0 ? ret : 0;
}

static void RunOpusPart(const void *data, size_t size, int mode, const char *what)
{
    static float buf[4096];
    double best = 0.0, best_decode = 0.0, seconds = 0.0;
    int round;

    for (round = 0; round < ROUNDS; ++round) {
        Uint64 start, frames = 0;
        double ms, decode_ms;
        int err, n;
        OggOpusFile *of = op_open_memory((const unsigned char *)data, size, &err);

        if (!of) {
            SDL_Log("DECODE opus: op_open_memory failed (%d)", err);
            return;
        }
        op_set_decode_callback(of, TimedOpusDecode, NULL);
        if (mode == 2) {
            op_set_dither_enabled(of, 0);
        }
        opus_decode_ticks = 0;
        start = SDL_GetPerformanceCounter();
        do {
            if (mode == 0) {
                n = op_read_float_stereo(of, buf, SDL_arraysize(buf));
            } else {
                n = op_read_stereo(of, (opus_int16 *)buf, SDL_arraysize(buf));
            }
            if (n > 0) {
                frames += n;
            }
        } while (n > 0);
        ms = (double)(SDL_GetPerformanceCounter() - start) * 1000.0 / (double)SDL_GetPerformanceFrequency();
        decode_ms = (double)opus_decode_ticks * 1000.0 / (double)SDL_GetPerformanceFrequency();
        op_free(of);
        seconds = (double)frames / 48000.0;
        if (round == 0 || ms < best) {
            best = ms;
            best_decode = decode_ms;
        }
    }
    if (seconds > 0.0) {
        SDL_Log("DECODE %-12s %-38s %6.2f ms per second of audio, of which libopus %6.2f",
                "opusfile", what, best / seconds, best_decode / seconds);
    }
}

static void RunOpusBreakdown(void)
{
    size_t size;
    void *data = ReadClip("music.opus", &size);

    if (!data) {
        SDL_Log("DECODE music.opus: %s", SDL_GetError());
        return;
    }
    RunOpusPart(data, size, 0, "float output");
    RunOpusPart(data, size, 1, "16-bit output, dithered");
    RunOpusPart(data, size, 2, "16-bit output, no dither");
    SDL_free(data);
}

int main(int argc, char *argv[])
{
    int freq, channels;
    Uint16 format;

    if (SDL_Init(SDL_INIT_AUDIO) < 0) {
        SDL_Log("DECODE SDL_Init failed: %s", SDL_GetError());
        return 1;
    }
    Mix_Init(MIX_INIT_OGG | MIX_INIT_MP3 | MIX_INIT_OPUS | MIX_INIT_FLAC | MIX_INIT_MOD);
    if (Mix_OpenAudio(MIX_FREQ, MIX_FORMAT, 2, 2048) < 0) {
        SDL_Log("DECODE Mix_OpenAudio failed: %s", Mix_GetError());
        return 1;
    }
    Mix_QuerySpec(&freq, &format, &channels);
    SDL_Log("DECODE mixer %d Hz, format 0x%04x, %d channels", freq, format, channels);

    RunClip("music.wav", "WAV 16 bit (no decoding)");
    RunClip("music.ogg", "Ogg Vorbis q5 (~160 kbit/s)");
    RunClip("music.mp3", "MP3 192 kbit/s (mpg123)");
    RunClip("music.opus", "Opus 128 kbit/s");
    RunOpusBreakdown();
    RunClip("music.flac", "FLAC");
    RunClip("music44.ogg", "Ogg Vorbis q5 44.1 kHz (+ resampling)");
    RunClip("music44.mp3", "MP3 192 kbit/s 44.1 kHz (+ resampling)");
    RunClip("music4.mod", "MOD 4 channels (modplug)");
    RunClip("music8.mod", "MOD 8 channels (modplug)");

    SDL_Log("DECODE done");
    Mix_CloseAudio();
    Mix_Quit();
    SDL_Quit();
    return 0;
}
