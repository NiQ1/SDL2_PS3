/*
  Music decoding CPU benchmark for the console ports of SDL_mixer.

  Times, in milliseconds of CPU per second of audio, how long SDL_mixer's
  decoders take to decode test clips into the mixer's format, the way it
  decodes music while playing. Mix_LoadWAV() decodes a whole clip through
  the same decoders, a mixer block at a time. The clips are read into memory
  first, so file access isn't timed.

  Opus is also split into libopus and opusfile's conversion. MP3, MP2, Opus
  and Ogg Vorbis decoding are checked against the source WAV (alignment,
  length, duration, and seeking and looping while playing through the audio
  device, with loop tags too), and their PPU load is measured. Ogg Vorbis
  is also decoded with both the SPU decoder and libvorbis on the PPU, and
  compared sample by sample.

  BENCHDECODE_VORBIS_ONLY=1 runs only the Vorbis playback checks,
  BENCHDECODE_VORBIS_SWEEP=1 compares the two Vorbis decoders on clips in
  sweep/ (s_<rate>_<channels>_q<quality>.ogg), and BENCHDECODE_VORBIS_EDGE=1
  tries damaged files (edge_*.ogg), 24 streams open at once and opening and
  closing over and over. BENCHDECODE_FLAC_ONLY=1 runs only the FLAC checks:
  the SPU decoder against libFLAC on the clips in flac/ and on damaged ones,
  seeking, looping, its PPU load and many streams at once.
  BENCHDECODE_OPUS_ONLY=1 does the same for Opus, with the clips in opus/.
  BENCHDECODE_MIDI_ONLY=1 measures MIDI (Timidity, with the patches in
  /app_home/timidity), with the songs in midi/.
  BENCHDECODE_MOD_ONLY=1 does the same for modplug (mixing on an SPU), with
  the songs in mod/.
  BENCHDECODE_MODULES_ONLY=1 checks when the decoder modules are loaded and
  unloaded: loaded by the first file that needs one, kept after it's freed,
  and unloaded by Mix_Quit() (or after it, by freeing the last music).

  The clips (30 seconds of stereo tones and noise at 48 kHz, plus some at
  other rates and settings, and generated 4 and 8 channel MODs) are made on
  the host and go in benchdecode/ next to the program. Needs no input and
  quits when done; results go to the log. Arguments of the form NAME=VALUE
  set hints, such as SDL_MIXER_PS3_SPU_DECODING=0. Without arguments (the
  Xbox 360 doesn't pass them), they're read from benchdecode.txt next to
  the program, separated by spaces or lines.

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

#ifdef __PS3__
#include <sys/ppu_thread.h>
#include <sys/prx.h>
#include <cell/sysmodule.h>
#endif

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

#ifdef __PS3__
/* PPU load: two lowest-priority threads count while something else runs; the
   share of their counting that's lost is PPU time taken by everything else
   (as the two hardware threads share the core, a fully busy thread shows as
   about half of its time). Calibrated against an idle second first. */
static volatile int spin_stop;
static volatile Uint64 spin_count[2];
static double spin_idle_rate;
static sys_ppu_thread_t spin_thread[2];
static Uint64 spin_start_ticks;

static void Spinner(uint64_t arg)
{
    volatile Uint64 *count = &spin_count[arg];

    while (!spin_stop) {
        ++*count;
    }
    sys_ppu_thread_exit(0);
}

static void SpinStart(void)
{
    int i;

    spin_stop = 0;
    for (i = 0; i < 2; ++i) {
        spin_count[i] = 0;
        sys_ppu_thread_create(&spin_thread[i], Spinner, (uint64_t)i, 3071, 16 * 1024,
                              SYS_PPU_THREAD_CREATE_JOINABLE, "bench spinner");
    }
    spin_start_ticks = SDL_GetPerformanceCounter();
}

/* Returns the PPU load in thread-milliseconds since SpinStart() */
static double SpinStop(void)
{
    const double ms = (double)(SDL_GetPerformanceCounter() - spin_start_ticks) * 1000.0 / (double)SDL_GetPerformanceFrequency();
    uint64_t status;
    double rate;

    spin_stop = 1;
    sys_ppu_thread_join(spin_thread[0], &status);
    sys_ppu_thread_join(spin_thread[1], &status);
    rate = (double)(spin_count[0] + spin_count[1]) / ms;
    if (spin_idle_rate == 0.0) {
        spin_idle_rate = rate;
        return 0.0;
    }
    return 2.0 * ms * (1.0 - rate / spin_idle_rate);
}

static void RunLoad(const char *name, const char *what)
{
    size_t size;
    void *data = ReadClip(name, &size);
    Mix_Chunk *chunk;
    double load;

    if (!data) {
        return;
    }
    if (spin_idle_rate == 0.0) {
        SpinStart();
        SDL_Delay(1000);
        SpinStop();
    }
    SpinStart();
    chunk = Mix_LoadWAV_RW(SDL_RWFromConstMem(data, (int)size), 1);
    load = SpinStop();
    if (chunk) {
        SDL_Log("DECODE %-12s %-38s PPU load %6.2f ms per second of audio", name, what,
                load / ((double)chunk->alen / (MIX_FREQ * 2 * 2)));
        Mix_FreeChunk(chunk);
    }
    SDL_free(data);
}
#endif /* __PS3__ */

/* The source WAV as native stereo 16-bit samples */
static Sint16 *source;
static int source_frames;

static SDL_bool LoadSource(void)
{
    size_t size;
    void *data = ReadClip("music.wav", &size);
    SDL_AudioSpec spec;
    Uint8 *buf;
    Uint32 len, i;

    if (!data) {
        return SDL_FALSE;
    }
    if (!SDL_LoadWAV_RW(SDL_RWFromConstMem(data, (int)size), 1, &spec, &buf, &len)) {
        SDL_free(data);
        return SDL_FALSE;
    }
    SDL_free(data);
    source = (Sint16 *)buf;
    source_frames = (int)(len / 4);
    for (i = 0; i < len / 2; ++i) {
        source[i] = (Sint16)SDL_SwapLE16((Uint16)source[i]);
    }
    return SDL_TRUE;
}

/* Signal to noise ratio of decoded stereo samples against the source from
   frame start, over count frames at the given offset. Mono decodes are
   compared with the average of the source channels. */
static double SNR(const Sint16 *dec, int start, int offset, int count, SDL_bool mono)
{
    double sig = 0.0, err = 0.0;
    int i;

    for (i = 0; i < count; ++i) {
        const Sint16 *s = source + (start + offset + i) * 2;
        const double s0 = mono ? (s[0] + s[1]) / 2.0 : s[0], s1 = mono ? s0 : s[1];
        const double d0 = dec[i * 2] - s0, d1 = dec[i * 2 + 1] - s1;
        sig += s0 * s0 + s1 * s1;
        err += d0 * d0 + d1 * d1;
    }
    return 10.0 * SDL_log10(sig / (err > 0.0 ? err : 1e-9));
}

/* The SNR over window frames at the offset within +-range frames where the
   first 4096 frames match best */
static double CompareWindow(const Sint16 *dec, int dec_frames, int start, int window, int range, SDL_bool mono, int *best_offset)
{
    const int probe = window < 4096 ? window : 4096;
    double best = -1000.0;
    int offset;

    *best_offset = 0;
    if (window > dec_frames) {
        return best;
    }
    for (offset = -range; offset <= range; ++offset) {
        double snr;

        if (start + offset < 0 || start + offset + window > source_frames) {
            continue;
        }
        snr = SNR(dec, start, offset, probe, mono);
        if (snr > best) {
            best = snr;
            *best_offset = offset;
        }
    }
    return best > -1000.0 ? SNR(dec, start, *best_offset, window, mono) : best;
}

static double Compare(const Sint16 *dec, int dec_frames, int start, int range, SDL_bool mono, int *best_offset)
{
    return CompareWindow(dec, dec_frames, start, 48000, range, mono, best_offset);
}

/* Decodes a whole MP3 and checks where it lines up with the source, its
   length, and the duration SDL_mixer reports */
static void CheckClip(const char *name, const char *what, SDL_bool mono)
{
    size_t size;
    void *data = ReadClip(name, &size);
    Mix_Chunk *chunk;
    Mix_Music *music;
    double snr, duration = -1.0;
    int offset, frames;

    if (!data) {
        return;
    }
    chunk = Mix_LoadWAV_RW(SDL_RWFromConstMem(data, (int)size), 1);
    music = Mix_LoadMUS_RW(SDL_RWFromConstMem(data, (int)size), 1);
    if (music) {
        duration = Mix_MusicDuration(music);
        Mix_FreeMusic(music);
    }
    if (!chunk) {
        SDL_Log("DECODE %-12s %s", name, Mix_GetError());
        SDL_free(data);
        return;
    }
    frames = (int)(chunk->alen / 4);
    snr = Compare((const Sint16 *)chunk->abuf + 48000 * 2, frames - 48000, 48000, 2400, mono, &offset);
    SDL_Log("DECODE %-12s %-38s SNR %5.1f dB, offset %+d, %d frames (source %d), duration %.4f s",
            name, what, snr, offset, frames, source_frames, duration);
    Mix_FreeChunk(chunk);
    SDL_free(data);
}

/* Captures what the mixer plays, after a seek */
static Sint16 *capture;
static int capture_frames, capture_max;
static SDL_atomic_t capturing;

static void SDLCALL CaptureMix(void *udata, Uint8 *stream, int len)
{
    const Sint16 *s = (const Sint16 *)stream;
    int frames = len / 4, i = 0;

    (void)udata;
    if (!SDL_AtomicGet(&capturing)) {
        return;
    }
    /* Skip the silence before the music starts */
    if (capture_frames == 0) {
        while (i < frames && s[i * 2] == 0 && s[i * 2 + 1] == 0) {
            ++i;
        }
    }
    for (; i < frames && capture_frames < capture_max; ++i, ++capture_frames) {
        capture[capture_frames * 2] = s[i * 2];
        capture[capture_frames * 2 + 1] = s[i * 2 + 1];
    }
}

/* Waits until frames have been captured; SDL_FALSE if the music stopped */
static SDL_bool WaitCapture(const char *name, int frames)
{
    Uint32 start = SDL_GetTicks();

    while (capture_frames < frames) {
        if (SDL_GetTicks() - start > 10000) {
            SDL_Log("DECODE %-12s STALLED at %d of %d frames, playing %d: %s", name, capture_frames, frames,
                    Mix_PlayingMusic(), Mix_GetError());
            return SDL_FALSE;
        }
        SDL_Delay(10);
    }
    return SDL_TRUE;
}

static void CheckSeek(const char *name, double position)
{
    size_t size;
    void *data = ReadClip(name, &size);
    Mix_Music *music;
    double snr;
    int offset;

    if (!data) {
        return;
    }
    music = Mix_LoadMUS_RW(SDL_RWFromConstMem(data, (int)size), 1);
    if (!music) {
        SDL_Log("DECODE %-12s %s", name, Mix_GetError());
        SDL_free(data);
        return;
    }
    capture_max = 48000 + 4800;
    capture = (Sint16 *)SDL_malloc(capture_max * 4);
    capture_frames = 0;
    SDL_AtomicSet(&capturing, 1);
    Mix_FadeInMusicPos(music, 0, 0, position);
    WaitCapture(name, capture_max);
    SDL_AtomicSet(&capturing, 0);
    Mix_HaltMusic();
    snr = Compare(capture, capture_frames, (int)(position * 48000), 2400, SDL_FALSE, &offset);
    SDL_Log("DECODE %-12s %-38s SNR %5.1f dB, offset %+d", name, "playing from a seek", snr, offset);
    SDL_free(capture);
    Mix_FreeMusic(music);
    SDL_free(data);
}

/* Plays the half second before the loop end twice: it should run straight
   into the loop start, the start of the music unless it has loop tags */
static void CheckLoopRange(const char *name, int loop_start, int loop_end)
{
    size_t size;
    void *data = ReadClip(name, &size);
    Mix_Music *music;
    double end_snr, start_snr;
    int end_offset, start_offset;

    if (!data) {
        return;
    }
    music = Mix_LoadMUS_RW(SDL_RWFromConstMem(data, (int)size), 1);
    if (!music) {
        SDL_Log("DECODE %-12s %s", name, Mix_GetError());
        SDL_free(data);
        return;
    }
    capture_max = 48000;
    capture = (Sint16 *)SDL_malloc(capture_max * 4);
    capture_frames = 0;
    SDL_AtomicSet(&capturing, 1);
    Mix_FadeInMusicPos(music, 2, 0, (loop_end - 24000) / 48000.0);
    WaitCapture(name, capture_max);
    SDL_AtomicSet(&capturing, 0);
    Mix_HaltMusic();
    end_snr = CompareWindow(capture, 23000, loop_end - 24000, 23000, 100, SDL_FALSE, &end_offset);
    start_snr = CompareWindow(capture + 24000 * 2, 24000, loop_start, 23000, 100, SDL_FALSE, &start_offset);
    SDL_Log("DECODE %-12s %-38s end SNR %5.1f dB offset %+d, then start SNR %5.1f dB offset %+d",
            name, loop_start ? "looping by its loop tags" : "looping", end_snr, end_offset, start_snr, start_offset);
    SDL_free(capture);
    Mix_FreeMusic(music);
    SDL_free(data);
}

/* Plays music while an MP3 sound effect is decoded, so two decoders share the
   SPU: the music has to stay in place, without gaps, and the effect has to
   decode correctly */
static void CheckLoop(const char *name)
{
    CheckLoopRange(name, 0, source_frames);
}

static void CheckTwoDecoders(const char *music_name, const char *chunk_name)
{
    size_t music_size, chunk_size;
    void *music_data = ReadClip(music_name, &music_size);
    void *chunk_data = ReadClip(chunk_name, &chunk_size);
    Mix_Music *music;
    Mix_Chunk *chunk;
    double load_ms, snr;
    int offset, second;

    if (!music_data || !chunk_data) {
        SDL_free(music_data);
        SDL_free(chunk_data);
        return;
    }
    music = Mix_LoadMUS_RW(SDL_RWFromConstMem(music_data, (int)music_size), 1);
    if (!music) {
        SDL_Log("DECODE %-12s %s", music_name, Mix_GetError());
        return;
    }
    capture_max = 48000 * 3;
    capture = (Sint16 *)SDL_malloc(capture_max * 4);
    capture_frames = 0;
    SDL_AtomicSet(&capturing, 1);
    Mix_FadeInMusicPos(music, 0, 0, 5.0);
    if (!WaitCapture(music_name, 4800)) {
        Mix_HaltMusic();
        SDL_free(capture);
        Mix_FreeMusic(music);
        SDL_free(music_data);
        SDL_free(chunk_data);
        return;
    }
    {
        const Uint64 start = SDL_GetPerformanceCounter();
        chunk = Mix_LoadWAV_RW(SDL_RWFromConstMem(chunk_data, (int)chunk_size), 1);
        load_ms = (double)(SDL_GetPerformanceCounter() - start) * 1000.0 / (double)SDL_GetPerformanceFrequency();
    }
    SDL_Log("DECODE %-12s %-38s loaded in %.0f ms while %.2f s of music played", chunk_name, "effect loaded during music",
            load_ms, capture_frames / 48000.0);
    WaitCapture(music_name, capture_max);
    SDL_AtomicSet(&capturing, 0);
    Mix_HaltMusic();

    for (second = 0; second < 2; ++second) {
        snr = Compare(capture + second * 48000 * 2, capture_frames - second * 48000, 5 * 48000 + second * 48000, 2400, SDL_FALSE, &offset);
        SDL_Log("DECODE %-12s %-38s second %d: SNR %5.1f dB, offset %+d", music_name, "music during the load", second + 1, snr, offset);
    }
    if (chunk) {
        snr = Compare((const Sint16 *)chunk->abuf + 48000 * 2, (int)(chunk->alen / 4) - 48000, 48000, 2400, SDL_FALSE, &offset);
        SDL_Log("DECODE %-12s %-38s SNR %5.1f dB, offset %+d, %u frames", chunk_name, "effect decoded alongside",
                snr, offset, chunk->alen / 4);
        Mix_FreeChunk(chunk);
    } else {
        SDL_Log("DECODE %-12s %s", chunk_name, Mix_GetError());
    }
    SDL_free(capture);
    Mix_FreeMusic(music);
    SDL_free(music_data);
    SDL_free(chunk_data);
}

/* Decodes the clip with the PS3's SPU decoders and with the PPU ones, and
   compares what they give sample by sample */
/* FNV-1a of the decoded audio, to compare runs with different builds */
static Uint32 Hash(const Uint8 *data, Uint32 len)
{
    Uint32 h = 2166136261u, i;

    for (i = 0; i < len; ++i) {
        h = (h ^ data[i]) * 16777619u;
    }
    return h;
}

static void CompareDecoders(const char *name, const char *what)
{
    size_t size;
    void *data = ReadClip(name, &size);
    Mix_Chunk *spu, *ppu;
    Uint32 i, n, diffs = 0;
    int max_diff = 0;

    if (!data) {
        return;
    }
    SDL_SetHint("SDL_MIXER_PS3_SPU_DECODING", "1");
    spu = Mix_LoadWAV_RW(SDL_RWFromConstMem(data, (int)size), 1);
    if (!spu) {
        SDL_Log("DECODE %-12s SPU: %s", name, Mix_GetError());
    }
    SDL_SetHint("SDL_MIXER_PS3_SPU_DECODING", "0");
    ppu = Mix_LoadWAV_RW(SDL_RWFromConstMem(data, (int)size), 1);
    SDL_SetHint("SDL_MIXER_PS3_SPU_DECODING", "1");
    if (spu && ppu) {
        const Sint16 *a = (const Sint16 *)spu->abuf;
        const Sint16 *b = (const Sint16 *)ppu->abuf;
        n = SDL_min(spu->alen, ppu->alen) / 2;
        for (i = 0; i < n; ++i) {
            const int d = SDL_abs(a[i] - b[i]);
            if (d) {
                ++diffs;
                if (d > max_diff) {
                    max_diff = d;
                }
            }
        }
        SDL_Log("DECODE %-12s %-38s SPU %u frames, PPU %u frames, %u samples differ, by %d at most, hash %08x",
                name, what, spu->alen / 4, ppu->alen / 4, diffs, max_diff, Hash(spu->abuf, spu->alen));
    }
    if (spu) {
        Mix_FreeChunk(spu);
    }
    if (ppu) {
        Mix_FreeChunk(ppu);
    }
    SDL_free(data);
}

/* Seeking and looping Ogg Vorbis while playing */
static void RunVorbisPlayback(void)
{
    CheckSeek("music.ogg", 0.0);
    CheckSeek("music.ogg", 12.345);
    CheckSeek("music_q10.ogg", 20.0);
    CheckSeek("music_mono.ogg", 0.5);
    CheckLoop("music.ogg");
    CheckLoopRange("music_loop.ogg", 480000, 960000);
    CheckTwoDecoders("music.ogg", "music_q0.ogg");
    CheckTwoDecoders("music.ogg", "music.mp3");
}

/* Plays a clip through the audio device for a second, to check that it
   plays at all (music is decoded on the audio thread) */
static void CheckPlays(const char *name, const char *what)
{
    size_t size;
    void *data = ReadClip(name, &size);
    Mix_Music *music;
    SDL_bool played;

    if (!data) {
        return;
    }
    music = Mix_LoadMUS_RW(SDL_RWFromConstMem(data, (int)size), 1);
    if (!music) {
        SDL_Log("DECODE %-12s %s", name, Mix_GetError());
        SDL_free(data);
        return;
    }
    capture_max = 48000;
    capture = (Sint16 *)SDL_malloc(capture_max * 4);
    capture_frames = 0;
    SDL_AtomicSet(&capturing, 1);
    Mix_PlayMusic(music, 0);
    played = WaitCapture(name, capture_max);
    SDL_AtomicSet(&capturing, 0);
    Mix_HaltMusic();
    SDL_Log("DECODE %-12s %-38s %s", name, what, played ? "played 1 s" : "FAILED to play");
    SDL_free(capture);
    Mix_FreeMusic(music);
    SDL_free(data);
}

/* FLAC: the SPU decoder against libFLAC, and playing it */
static void RunFlac(void)
{
    static const char *clips[] = {
        "music.flac", "music_loop.flac",
        "flac/f_indep.flac", "flac/f_left_side.flac", "flac/f_right_side.flac", "flac/f_mid_side.flac",
        "flac/f_l0.flac", "flac/f_l5.flac", "flac/f_l8.flac", "flac/f_l12.flac",
        "flac/f_mono.flac", "flac/f_24.flac", "flac/f_24l12.flac", "flac/f_6ch.flac", "flac/f_8ch24.flac",
        "flac/f_3ch.flac", "flac/f_44.flac", "flac/f_fs192.flac", "flac/f_fs16384.flac", "flac/f_tiny.flac",
        "flac/f_nototal.flac", "flac/f_ogg.oga",
        "flac/e_bits1.flac", "flac/e_bits2.flac", "flac/e_bits3.flac", "flac/e_half.flac",
        "flac/e_hole.flac", "flac/e_junk.flac", "flac/e_noframes.flac"
    };
    Mix_Music *open_music[24];
    size_t size;
    void *data;
    int k, opened = 0;

    for (k = 0; k < (int)SDL_arraysize(clips); ++k) {
        /* Which interface takes it, in the log */
        data = ReadClip(clips[k], &size);
        if (data) {
            Mix_Music *m = Mix_LoadMUS_RW(SDL_RWFromConstMem(data, (int)size), 1);
            if (m) {
                Mix_FreeMusic(m);
            }
            SDL_free(data);
        }
        CompareDecoders(clips[k], "FLAC");
    }
#ifdef __PS3__
    RunLoad("music.flac", "FLAC 16 bit");
    RunLoad("flac/f_24.flac", "FLAC 24 bit");
    RunLoad("flac/f_l12.flac", "FLAC level 12");
#endif
    if (LoadSource()) {
        CheckClip("music.flac", "FLAC", SDL_FALSE);
        CheckClip("flac/f_mono.flac", "FLAC mono", SDL_TRUE);
        Mix_SetPostMix(CaptureMix, NULL);
        CheckSeek("music.flac", 0.0);
        CheckSeek("music.flac", 12.345);
        CheckSeek("flac/f_24.flac", 20.0);
        CheckSeek("flac/f_fs192.flac", 7.77);
        CheckSeek("music.flac", 28.9);
        CheckLoop("music.flac");
        CheckLoopRange("music_loop.flac", 480000, 960000);
        CheckTwoDecoders("music.flac", "flac/f_l12.flac");
        CheckTwoDecoders("music.flac", "music.ogg");
        CheckPlays("flac/f_6ch.flac", "FLAC 5.1 playing");
        CheckPlays("flac/f_8ch24.flac", "FLAC 7.1 24 bit playing");
        Mix_SetPostMix(NULL, NULL);
        SDL_FreeWAV((Uint8 *)source);
    }

    /* Many at once, then opening and closing over and over */
    data = ReadClip("music.flac", &size);
    if (!data) {
        return;
    }
    for (k = 0; k < 24; ++k) {
        open_music[k] = Mix_LoadMUS_RW(SDL_RWFromConstMem(data, (int)size), 1);
        if (open_music[k]) {
            ++opened;
        } else {
            SDL_Log("DECODE open %d failed: %s", k, Mix_GetError());
        }
    }
    SDL_Log("DECODE %d of 24 FLAC open at once", opened);
    for (k = 0; k < 24; ++k) {
        if (open_music[k]) {
            Mix_PlayMusic(open_music[k], 0);
            SDL_Delay(50);
        }
    }
    Mix_HaltMusic();
    for (k = 0; k < 24; ++k) {
        if (open_music[k]) {
            Mix_FreeMusic(open_music[k]);
        }
    }
    {
        const Uint64 start = SDL_GetPerformanceCounter();
        for (k = 0; k < 200; ++k) {
            Mix_Music *m = Mix_LoadMUS_RW(SDL_RWFromConstMem(data, (int)size), 1);
            if (!m) {
                SDL_Log("DECODE churn %d failed: %s", k, Mix_GetError());
                break;
            }
            if (k % 20 == 0) {
                Mix_PlayMusic(m, 0);
                SDL_Delay(30);
                Mix_HaltMusic();
            }
            Mix_FreeMusic(m);
        }
        SDL_Log("DECODE FLAC churn: %d opened and freed, %.2f ms each", k,
                (double)(SDL_GetPerformanceCounter() - start) * 1000.0 / SDL_GetPerformanceFrequency() / (k ? k : 1));
    }
    SDL_free(data);
}

/* Opus: the SPU decoder against libopus on the PPU, and playing it */
static void RunOpus(void)
{
    static const char *clips[] = {
        "music.opus", "music_loop.opus",
        "opus/o_mono.opus", "opus/o_256k.opus", "opus/o_32k.opus", "opus/o_16k.opus",
        "opus/o_voip12.opus", "opus/o_silk40.opus", "opus/o_silk60.opus", "opus/o_silk60st.opus", "opus/o_hyb60st.opus", "opus/o_fd2_5.opus",
        "opus/o_fd40.opus", "opus/o_fd60.opus", "opus/o_fd120.opus", "opus/o_sw16k.opus",
        "opus/o_sw20k.opus", "opus/o_sw24k.opus", "opus/o_sw40k.opus", "opus/o_sw48k.opus",
        "opus/o_alt.opus", "opus/o_mixed.opus", "opus/o_mixed60.opus", "opus/o_gain.opus", "opus/o_gainneg.opus",
        "opus/o_tiny.opus", "opus/o_3ch.opus", "opus/o_6ch.opus",
        "opus/e_bits1.opus", "opus/e_bits2.opus", "opus/e_raw.opus", "opus/e_half.opus", "opus/e_hole.opus"
    };
    Mix_Music *open_music[24];
    size_t size;
    void *data;
    int k, opened = 0;

    for (k = 0; k < (int)SDL_arraysize(clips); ++k) {
        /* Which interface takes it, in the log */
        data = ReadClip(clips[k], &size);
        if (data) {
            Mix_Music *m = Mix_LoadMUS_RW(SDL_RWFromConstMem(data, (int)size), 1);
            if (m) {
                Mix_FreeMusic(m);
            }
            SDL_free(data);
        }
        CompareDecoders(clips[k], "Opus");
    }
#ifdef __PS3__
    RunLoad("music.opus", "Opus 128 kbit/s");
    RunLoad("opus/o_256k.opus", "Opus 256 kbit/s");
    RunLoad("opus/o_mono.opus", "Opus 64 kbit/s mono");
    RunLoad("opus/o_32k.opus", "Opus 32 kbit/s (hybrid)");
    RunLoad("opus/o_voip12.opus", "Opus 12 kbit/s (SILK)");
    SDL_SetHint("SDL_MIXER_PS3_SPU_DECODING", "0");
    RunLoad("music.opus", "Opus 128 kbit/s, libopus on the PPU");
    RunLoad("opus/o_32k.opus", "Opus 32 kbit/s, libopus on the PPU");
    SDL_SetHint("SDL_MIXER_PS3_SPU_DECODING", "1");
#endif
    if (LoadSource()) {
        CheckClip("music.opus", "Opus 128 kbit/s", SDL_FALSE);
        CheckClip("opus/o_mono.opus", "Opus mono", SDL_TRUE);
        CheckClip("opus/o_fd120.opus", "Opus 120 ms packets", SDL_FALSE);
        Mix_SetPostMix(CaptureMix, NULL);
        CheckSeek("music.opus", 0.0);
        CheckSeek("music.opus", 12.345);
        CheckSeek("opus/o_256k.opus", 20.0);
        CheckSeek("opus/o_fd2_5.opus", 7.77);
        CheckSeek("music.opus", 28.9);
        CheckLoop("music.opus");
        CheckLoopRange("music_loop.opus", 480000, 960000);
        CheckTwoDecoders("music.opus", "opus/o_256k.opus");
        CheckTwoDecoders("music.opus", "music.ogg");
        Mix_SetPostMix(NULL, NULL);
        SDL_FreeWAV((Uint8 *)source);
    }

    /* Many at once, then opening and closing over and over */
    data = ReadClip("music.opus", &size);
    if (!data) {
        return;
    }
    for (k = 0; k < 24; ++k) {
        open_music[k] = Mix_LoadMUS_RW(SDL_RWFromConstMem(data, (int)size), 1);
        if (open_music[k]) {
            ++opened;
        } else {
            SDL_Log("DECODE open %d failed: %s", k, Mix_GetError());
        }
    }
    SDL_Log("DECODE %d of 24 Opus open at once", opened);
    for (k = 0; k < 24; ++k) {
        if (open_music[k]) {
            Mix_PlayMusic(open_music[k], 0);
            SDL_Delay(50);
        }
    }
    Mix_HaltMusic();
    for (k = 0; k < 24; ++k) {
        if (open_music[k]) {
            Mix_FreeMusic(open_music[k]);
        }
    }
    {
        const Uint64 start = SDL_GetPerformanceCounter();
        for (k = 0; k < 200; ++k) {
            Mix_Music *m = Mix_LoadMUS_RW(SDL_RWFromConstMem(data, (int)size), 1);
            if (!m) {
                SDL_Log("DECODE churn %d failed: %s", k, Mix_GetError());
                break;
            }
            if (k % 20 == 0) {
                Mix_PlayMusic(m, 0);
                SDL_Delay(30);
                Mix_HaltMusic();
            }
            Mix_FreeMusic(m);
        }
        SDL_Log("DECODE Opus churn: %d opened and freed, %.2f ms each", k,
                (double)(SDL_GetPerformanceCounter() - start) * 1000.0 / SDL_GetPerformanceFrequency() / (k ? k : 1));
    }
    SDL_free(data);
}

#ifdef __PS3__
/* PPU load while music plays as usual, for the given seconds */
static void RunPlayLoad(const char *name, const char *what, int seconds)
{
    size_t size;
    void *data = ReadClip(name, &size);
    Mix_Music *music;
    Uint64 start;
    double open_ms, load;

    if (!data) {
        SDL_Log("DECODE %s: %s", name, SDL_GetError());
        return;
    }
    if (spin_idle_rate == 0.0) {
        SpinStart();
        SDL_Delay(1000);
        SpinStop();
    }
    start = SDL_GetPerformanceCounter();
    music = Mix_LoadMUS_RW(SDL_RWFromConstMem(data, (int)size), 1);
    open_ms = (double)(SDL_GetPerformanceCounter() - start) * 1000.0 / (double)SDL_GetPerformanceFrequency();
    if (!music) {
        SDL_Log("DECODE %s: %s", name, Mix_GetError());
        SDL_free(data);
        return;
    }
    Mix_PlayMusic(music, -1);
    SDL_Delay(500);
    SpinStart();
    SDL_Delay(seconds * 1000);
    load = SpinStop();
    Mix_HaltMusic();
    Mix_FreeMusic(music);
    SDL_Log("DECODE %-12s %-38s playing: PPU load %6.2f ms per second, opened in %.0f ms",
            name, what, load / seconds, open_ms);
    SDL_free(data);
}

/* Plays a MIDI song from a position with the given SPU decoding hint and
   captures frames of it; NULL if it didn't play */
static Sint16 *CapturePlay(const char *name, const char *spu, double position, int loops, int frames)
{
    size_t size;
    void *data = ReadClip(name, &size);
    Mix_Music *music;
    Sint16 *result = NULL;

    if (!data) {
        return NULL;
    }
    SDL_SetHint("SDL_MIXER_PS3_SPU_DECODING", spu);
    music = Mix_LoadMUS_RW(SDL_RWFromConstMem(data, (int)size), 1);
    SDL_SetHint("SDL_MIXER_PS3_SPU_DECODING", "1");
    if (!music) {
        SDL_Log("DECODE %-12s %s", name, Mix_GetError());
        SDL_free(data);
        return NULL;
    }
    capture_max = frames;
    capture = (Sint16 *)SDL_malloc(capture_max * 4);
    capture_frames = 0;
    SDL_AtomicSet(&capturing, 1);
    Mix_FadeInMusicPos(music, loops, 0, position);
    if (WaitCapture(name, capture_max)) {
        result = capture;
    } else {
        SDL_free(capture);
    }
    SDL_AtomicSet(&capturing, 0);
    capture = NULL;
    Mix_HaltMusic();
    Mix_FreeMusic(music);
    SDL_free(data);
    return result;
}

/* The SPU's playback against Timidity's on the PPU, from a seek (and over
   the loop back to the start when loops is set) */
static void CheckPlay(const char *name, const char *what, double position, int loops, int frames)
{
    Sint16 *ppu = CapturePlay(name, "0", position, loops, frames);
    Sint16 *spu = ppu ? CapturePlay(name, "1", position, loops, frames) : NULL;

    if (ppu && spu) {
        const Sint16 *saved_source = source;
        const int saved_frames = source_frames;
        int offset, i, diffs = 0, max_diff = 0;
        double snr;

        source = ppu;
        source_frames = frames;
        snr = CompareWindow(spu, frames, 0, frames - 4800, 2400, SDL_FALSE, &offset);
        source = (Sint16 *)saved_source;
        source_frames = saved_frames;
        for (i = 0; i < frames * 2; ++i) {
            const int d = SDL_abs(spu[i] - ppu[i]);
            if (d) {
                ++diffs;
                max_diff = SDL_max(max_diff, d);
            }
        }
        SDL_Log("DECODE %-12s %-38s SNR %5.1f dB against the PPU, offset %+d, %d samples differ, by %d at most",
                name, what, snr, offset, diffs, max_diff);
    }
    SDL_free(ppu);
    SDL_free(spu);
}

/* Where in a capture the song starts again after a loop, and how well it
   matches the song's start (decoded by Timidity on the PPU) */
static void FindMidiRestart(const char *name, const char *what, const Sint16 *cap, int frames, const Mix_Chunk *ref)
{
    const Sint16 *saved_source = source;
    const int saved_frames = source_frames;
    double best = -1000.0, snr;
    int k, best_k = -1, offset;

    source = (Sint16 *)ref->abuf;
    source_frames = (int)(ref->alen / 4);
    for (k = 0; k + 48000 <= frames; k += 16) {
        snr = SNR(cap + k * 2, 0, 0, 1024, SDL_FALSE);
        if (snr > best) {
            best = snr;
            best_k = k;
        }
    }
    if (best_k >= 0) {
        for (k = SDL_max(0, best_k - 16); k < best_k + 16; ++k) {
            snr = SNR(cap + k * 2, 0, 0, 1024, SDL_FALSE);
            if (snr > best) {
                best = snr;
                best_k = k;
            }
        }
        snr = CompareWindow(cap + best_k * 2, frames - best_k, 0, 48000, 0, SDL_FALSE, &offset);
        SDL_Log("DECODE %-12s %-38s starts again at frame %d of the capture, SNR %5.1f dB over a second",
                name, what, best_k, snr);
    }
    source = (Sint16 *)saved_source;
    source_frames = saved_frames;
}

static void CheckMidiLoop(const char *name, double position)
{
    size_t size;
    void *data = ReadClip(name, &size);
    Mix_Chunk *ref;
    Sint16 *cap;

    if (!data) {
        return;
    }
    SDL_SetHint("SDL_MIXER_PS3_SPU_DECODING", "0");
    ref = Mix_LoadWAV_RW(SDL_RWFromConstMem(data, (int)size), 1);
    SDL_SetHint("SDL_MIXER_PS3_SPU_DECODING", "1");
    SDL_free(data);
    if (!ref) {
        return;
    }
    /* Timidity's volume when decoding to a chunk */
    Mix_VolumeMusic(70);
    cap = CapturePlay(name, "0", position, 2, 48000 * 4);
    if (cap) {
        FindMidiRestart(name, "looping, Timidity on the PPU", cap, 48000 * 4, ref);
        SDL_free(cap);
    }
    cap = CapturePlay(name, "1", position, 2, 48000 * 4);
    if (cap) {
        FindMidiRestart(name, "looping on the SPU", cap, 48000 * 4, ref);
        SDL_free(cap);
    }
    Mix_VolumeMusic(MIX_MAX_VOLUME);
    Mix_FreeChunk(ref);
}

static void RunMidi(void)
{
    static const struct { const char *name, *what; } songs[] = {
        { "midi/m_piano.mid", "MIDI piano, 1 channel" },
        { "midi/m_band.mid", "MIDI band, 5 channels" },
        { "midi/m_dense.mid", "MIDI dense, 15 channels" },
    };
    Mix_Music *open_music[8];
    size_t size;
    void *data;
    int i, opened = 0;

    for (i = 0; i < (int)SDL_arraysize(songs); ++i) {
        CompareDecoders(songs[i].name, songs[i].what);
    }
    for (i = 0; i < (int)SDL_arraysize(songs); ++i) {
        RunLoad(songs[i].name, songs[i].what);
        SDL_SetHint("SDL_MIXER_PS3_SPU_DECODING", "0");
        RunLoad(songs[i].name, "  the same, Timidity on the PPU");
        SDL_SetHint("SDL_MIXER_PS3_SPU_DECODING", "1");
    }
    RunPlayLoad("music.wav", "WAV", 10);
    for (i = 0; i < (int)SDL_arraysize(songs); ++i) {
        RunPlayLoad(songs[i].name, songs[i].what, 10);
        SDL_SetHint("SDL_MIXER_PS3_SPU_DECODING", "0");
        RunPlayLoad(songs[i].name, "  the same, Timidity on the PPU", 10);
        SDL_SetHint("SDL_MIXER_PS3_SPU_DECODING", "1");
    }

    /* Playing, seeking and looping, against the PPU */
    Mix_SetPostMix(CaptureMix, NULL);
    CheckPlay("midi/m_band.mid", "playing from the start", 0.0, 0, 48000 * 3);
    CheckPlay("midi/m_dense.mid", "playing from a seek", 12.345, 0, 48000 * 3);
    CheckPlay("midi/m_piano.mid", "playing from a seek", 31.0, 0, 48000 * 3);
    /* Not against the PPU: Timidity there leaves the end of the song's last
       buffer unwritten, and goes on out of step by it */
    CheckMidiLoop("midi/m_band.mid", 58.5);
    CheckMidiLoop("midi/m_piano.mid", 58.5);
    Mix_SetPostMix(NULL, NULL);

    /* An effect made from MIDI while MIDI music plays: two songs on the SPU */
    data = ReadClip("midi/m_dense.mid", &size);
    if (data) {
        Mix_Music *music = Mix_LoadMUS_RW(SDL_RWFromConstMem(data, (int)size), 1);
        if (music) {
            Mix_PlayMusic(music, -1);
            SDL_Delay(500);
            CompareDecoders("midi/m_band.mid", "decoded while MIDI music plays");
            Mix_HaltMusic();
            Mix_FreeMusic(music);
        }
        SDL_free(data);
    }

    /* Many at once, and opening and closing over and over */
    data = ReadClip("midi/m_band.mid", &size);
    if (data) {
        Uint64 start;
        int k;

        for (k = 0; k < (int)SDL_arraysize(open_music); ++k) {
            open_music[k] = Mix_LoadMUS_RW(SDL_RWFromConstMem(data, (int)size), 1);
            if (open_music[k]) {
                ++opened;
            } else {
                SDL_Log("DECODE open %d failed: %s", k, Mix_GetError());
            }
        }
        SDL_Log("DECODE %d of %d MIDI open at once", opened, (int)SDL_arraysize(open_music));
        for (k = 0; k < (int)SDL_arraysize(open_music); ++k) {
            if (open_music[k]) {
                Mix_PlayMusic(open_music[k], 0);
                SDL_Delay(50);
            }
        }
        Mix_HaltMusic();
        for (k = 0; k < (int)SDL_arraysize(open_music); ++k) {
            if (open_music[k]) {
                Mix_FreeMusic(open_music[k]);
            }
        }
        start = SDL_GetPerformanceCounter();
        for (k = 0; k < 50; ++k) {
            Mix_Music *m = Mix_LoadMUS_RW(SDL_RWFromConstMem(data, (int)size), 1);
            if (!m) {
                SDL_Log("DECODE churn %d failed: %s", k, Mix_GetError());
                break;
            }
            if (k % 10 == 0) {
                Mix_PlayMusic(m, 0);
                SDL_Delay(30);
                Mix_HaltMusic();
            }
            Mix_FreeMusic(m);
        }
        SDL_Log("DECODE MIDI churn: %d opened and freed, %.2f ms each", k,
                (double)(SDL_GetPerformanceCounter() - start) * 1000.0 / SDL_GetPerformanceFrequency() / (k ? k : 1));
        SDL_free(data);
    }
}

static void RunMod(void);

static int SDLCALL RunModThread(void *unused)
{
    (void)unused;
    RunMod();
    return 0;
}

static int SDLCALL RunMidiThread(void *unused)
{
    (void)unused;
    RunMidi();
    return 0;
}

/* Whether a decoder module is loaded: a PRX module by its name, or one of
   the firmware's (name NULL) by its system module ID */
static SDL_bool ModuleLoaded(const char *name, uint16_t sysmodule)
{
    if (name) {
        return sys_prx_get_module_id_by_name(name, 0, NULL) >= 0 ? SDL_TRUE : SDL_FALSE;
    }
    return cellSysmoduleIsLoaded(sysmodule) == CELL_SYSMODULE_LOADED ? SDL_TRUE : SDL_FALSE;
}

/* Opens and frees a file as music, returning the milliseconds it took or
   a negative number if it didn't open */
static double OpenAndFree(void *data, size_t size, Mix_MusicType type)
{
    const Uint64 start = SDL_GetPerformanceCounter();
    Mix_Music *music = Mix_LoadMUSType_RW(SDL_RWFromConstMem(data, (int)size), type, 1);

    if (!music) {
        return -1.0;
    }
    Mix_FreeMusic(music);
    return (double)(SDL_GetPerformanceCounter() - start) * 1000.0 / (double)SDL_GetPerformanceFrequency();
}

static const char *YesNo(SDL_bool b)
{
    return b ? "yes" : "no";
}

/* When the decoder modules are loaded and unloaded */
static void RunModules(void)
{
    static const struct
    {
        const char *file;
        Mix_MusicType type;
        SDL_bool chunk; /* Mix_LoadWAV() can tell what it is */
        const char *module;
        uint16_t sysmodule;
    } formats[] = {
        { "music.ogg", MUS_OGG, SDL_TRUE, "SDL_vorbis", 0 },
        { "music.opus", MUS_OPUS, SDL_TRUE, "SDL_opus", 0 },
        { "music.flac", MUS_FLAC, SDL_TRUE, "SDL_flac", 0 },
        { "mod/m_4ch.mod", MUS_MOD, SDL_TRUE, "SDL_modplug", 0 },
        { "midi/m_piano.mid", MUS_MID, SDL_TRUE, "SDL_midi", 0 },
        { "music.mp3", MUS_MP3, SDL_TRUE, NULL, CELL_SYSMODULE_ADEC_MP3 },
        { "music.mp2", MUS_MP3, SDL_FALSE, NULL, CELL_SYSMODULE_ADEC_M2BC },
        { "music.mp1", MUS_MP3, SDL_FALSE, "SDL_mpg123", 0 },
    };
    int i;

    for (i = 0; i < (int)SDL_arraysize(formats); ++i) {
        const char *module = formats[i].module;
        const uint16_t sysmodule = formats[i].sysmodule;
        size_t size;
        void *data = ReadClip(formats[i].file, &size);
        SDL_bool before, kept, kept_open, after_open, kept_chunk = SDL_FALSE, after_chunk = SDL_FALSE, reopened, ok;
        double first, again;
        Mix_Music *music;

        if (!data) {
            SDL_Log("DECODE modules %-18s missing", formats[i].file);
            continue;
        }
        before = ModuleLoaded(module, sysmodule);
        first = OpenAndFree(data, size, formats[i].type);
        kept = ModuleLoaded(module, sysmodule);
        again = OpenAndFree(data, size, formats[i].type);

        /* Mix_Quit() with music open unloads the module when it's freed */
        music = Mix_LoadMUSType_RW(SDL_RWFromConstMem(data, (int)size), formats[i].type, 1);
        Mix_Quit();
        kept_open = ModuleLoaded(module, sysmodule);
        Mix_FreeMusic(music);
        after_open = ModuleLoaded(module, sysmodule);

        /* The same for a chunk, which is decoded when it's loaded */
        if (formats[i].chunk) {
            Mix_Chunk *chunk = Mix_LoadWAV_RW(SDL_RWFromConstMem(data, (int)size), 1);
            if (chunk) {
                Mix_FreeChunk(chunk);
            }
            kept_chunk = ModuleLoaded(module, sysmodule);
            Mix_Quit();
            after_chunk = ModuleLoaded(module, sysmodule);
        }

        /* After the audio device is closed and opened again */
        OpenAndFree(data, size, formats[i].type);
        Mix_CloseAudio();
        Mix_OpenAudio(MIX_FREQ, MIX_FORMAT, 2, 2048);
        music = Mix_LoadMUSType_RW(SDL_RWFromConstMem(data, (int)size), formats[i].type, 1);
        reopened = music && Mix_PlayMusic(music, 0) == 0;
        SDL_Delay(200);
        Mix_HaltMusic();
        Mix_FreeMusic(music);
        Mix_Quit();

        ok = !before && first >= 0.0 && kept && again >= 0.0 && kept_open && !after_open &&
             (!formats[i].chunk || (kept_chunk && !after_chunk)) && reopened &&
             !ModuleLoaded(module, sysmodule);
        SDL_Log("DECODE modules %-18s before %s, kept %s (opened in %.2f ms, then %.2f ms), "
                "Mix_Quit() with music open %s, freed %s, chunk %s/%s, reopened audio %s: %s",
                formats[i].file, YesNo(before), YesNo(kept), first, again, YesNo(kept_open),
                YesNo(after_open), formats[i].chunk ? YesNo(kept_chunk) : "-",
                formats[i].chunk ? YesNo(after_chunk) : "-", YesNo(reopened), ok ? "ok" : "WRONG");
        SDL_free(data);
    }
}

static int SDLCALL RunModulesThread(void *unused)
{
    (void)unused;
    RunModules();
    return 0;
}

/* libmodplug's mixing on an SPU against on the PPU, and what it costs */
static void RunMod(void)
{
    static const struct { const char *name, *what; } songs[] = {
        { "mod/m_4ch.mod", "MOD 4 channels" },
        { "mod/m_8ch.mod", "MOD 8 channels" },
        { "mod/m_16ch.mod", "MOD 16 channels" },
        { "mod/m_32ch.mod", "MOD 32 channels" },
        { "mod/m_xm.xm", "XM 24 channels, 16 bit, ping-pong" },
        { "mod/m_it.it", "IT 32 channels, stereo, filters" },
        { "music4.mod", "MOD 4 channels (older clip)" },
    };
    Mix_Music *open_music[8];
    size_t size;
    void *data;
    int i, opened = 0;

    for (i = 0; i < (int)SDL_arraysize(songs); ++i) {
        CompareDecoders(songs[i].name, songs[i].what);
    }
    for (i = 0; i < (int)SDL_arraysize(songs); ++i) {
        RunLoad(songs[i].name, songs[i].what);
        SDL_SetHint("SDL_MIXER_PS3_SPU_DECODING", "0");
        RunLoad(songs[i].name, "  the same, mixed on the PPU");
        SDL_SetHint("SDL_MIXER_PS3_SPU_DECODING", "1");
    }
    RunPlayLoad("music.wav", "WAV", 10);
    for (i = 0; i < (int)SDL_arraysize(songs); ++i) {
        RunPlayLoad(songs[i].name, songs[i].what, 10);
        SDL_SetHint("SDL_MIXER_PS3_SPU_DECODING", "0");
        RunPlayLoad(songs[i].name, "  the same, mixed on the PPU", 10);
        SDL_SetHint("SDL_MIXER_PS3_SPU_DECODING", "1");
    }

    /* Playing, seeking and looping, against the PPU */
    Mix_SetPostMix(CaptureMix, NULL);
    CheckPlay("mod/m_it.it", "playing from the start", 0.0, 0, 48000 * 3);
    CheckPlay("mod/m_xm.xm", "playing from a seek", 12.345, 0, 48000 * 3);
    CheckPlay("mod/m_32ch.mod", "playing from a seek", 31.0, 0, 48000 * 3);
    CheckPlay("mod/m_it.it", "looping", 59.0, 2, 48000 * 4);
    Mix_SetPostMix(NULL, NULL);

    /* An effect made from a MOD while MOD music plays: both on the SPU */
    data = ReadClip("mod/m_it.it", &size);
    if (data) {
        Mix_Music *music = Mix_LoadMUS_RW(SDL_RWFromConstMem(data, (int)size), 1);
        if (music) {
            Mix_PlayMusic(music, -1);
            SDL_Delay(500);
            CompareDecoders("mod/m_xm.xm", "decoded while MOD music plays");
            Mix_HaltMusic();
            Mix_FreeMusic(music);
        }
        SDL_free(data);
    }

    /* Many at once, and loading and freeing over and over (the module and
       its SPU task go each time the last song is freed) */
    data = ReadClip("mod/m_xm.xm", &size);
    if (data) {
        Uint64 start;
        int k;

        for (k = 0; k < (int)SDL_arraysize(open_music); ++k) {
            open_music[k] = Mix_LoadMUS_RW(SDL_RWFromConstMem(data, (int)size), 1);
            if (open_music[k]) {
                ++opened;
            } else {
                SDL_Log("DECODE open %d failed: %s", k, Mix_GetError());
            }
        }
        SDL_Log("DECODE %d of %d MODs open at once", opened, (int)SDL_arraysize(open_music));
        for (k = 0; k < (int)SDL_arraysize(open_music); ++k) {
            if (open_music[k]) {
                Mix_PlayMusic(open_music[k], 0);
                SDL_Delay(50);
            }
        }
        Mix_HaltMusic();
        for (k = 0; k < (int)SDL_arraysize(open_music); ++k) {
            if (open_music[k]) {
                Mix_FreeMusic(open_music[k]);
            }
        }
        start = SDL_GetPerformanceCounter();
        for (k = 0; k < 50; ++k) {
            Mix_Music *m = Mix_LoadMUS_RW(SDL_RWFromConstMem(data, (int)size), 1);
            if (!m) {
                SDL_Log("DECODE churn %d failed: %s", k, Mix_GetError());
                break;
            }
            Mix_PlayMusic(m, 0);
            SDL_Delay(30);
            Mix_HaltMusic();
            Mix_FreeMusic(m);
        }
        SDL_Log("DECODE MOD churn: %d loaded, played and freed, %.2f ms each", k,
                (double)(SDL_GetPerformanceCounter() - start) * 1000.0 / SDL_GetPerformanceFrequency() / (k ? k : 1));
        SDL_free(data);
    }
}
#endif /* __PS3__ */

static int SDLCALL RunOpusThread(void *unused)
{
    (void)unused;
    RunOpus();
    return 0;
}

/* music_flac.c puts a whole frame on the stack, more than the main thread
   has for 8 channels or long frames */
static int SDLCALL RunFlacThread(void *unused)
{
    (void)unused;
    RunFlac();
    return 0;
}

/* The arguments from benchdecode.txt next to the program */
static int ReadArguments(char *argv[], int max)
{
    static char line[1024];
    char *base = SDL_GetBasePath();
    char *path = NULL;
    SDL_RWops *file;
    size_t len = 0;
    int argc = 1;
    char *p;

    if (base) {
        SDL_asprintf(&path, "%sbenchdecode.txt", base);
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
    int freq, channels, i;
    Uint16 format;
    char *file_argv[16] = { "benchdecode" };

    if (argc < 2) {
        argc = ReadArguments(file_argv, SDL_arraysize(file_argv));
        argv = file_argv;
    }
    SDL_SetHint("SDL_MIXER_DEBUG_MUSIC_INTERFACES", "1");
    for (i = 1; i < argc; ++i) {
        char *value = SDL_strchr(argv[i], '=');
        if (value) {
            *value++ = '\0';
            SDL_SetHint(argv[i], value);
            SDL_Log("DECODE hint %s=%s", argv[i], value);
        }
    }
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

    if (SDL_GetHintBoolean("BENCHDECODE_VORBIS_EDGE", SDL_FALSE)) {
        static const char *edge[] = { "edge_bits1.ogg", "edge_bits2.ogg", "edge_bits3.ogg", "edge_bits4.ogg", "edge_half.ogg", "edge_headers.ogg", "edge_corrupt.ogg", "edge_hole.ogg", "edge_empty.ogg", "missing.ogg" };
        Mix_Music *open_music[24];
        size_t size;
        void *data = ReadClip("music.ogg", &size);
        int k, opened = 0;

        for (k = 0; k < (int)SDL_arraysize(edge); ++k) {
            CompareDecoders(edge[k], "edge case");
        }
        /* Many at once */
        for (k = 0; k < 24; ++k) {
            open_music[k] = Mix_LoadMUS_RW(SDL_RWFromConstMem(data, (int)size), 1);
            if (open_music[k]) {
                ++opened;
            } else {
                SDL_Log("DECODE open %d failed: %s", k, Mix_GetError());
            }
        }
        SDL_Log("DECODE %d of 24 open at once", opened);
        for (k = 0; k < 24; ++k) {
            if (open_music[k]) {
                Mix_PlayMusic(open_music[k], 0);
                SDL_Delay(50);
            }
        }
        Mix_HaltMusic();
        for (k = 0; k < 24; ++k) {
            if (open_music[k]) {
                Mix_FreeMusic(open_music[k]);
            }
        }
        /* Opening and closing over and over */
        {
            const Uint64 start = SDL_GetPerformanceCounter();
            for (k = 0; k < 200; ++k) {
                Mix_Music *m = Mix_LoadMUS_RW(SDL_RWFromConstMem(data, (int)size), 1);
                if (!m) {
                    SDL_Log("DECODE churn %d failed: %s", k, Mix_GetError());
                    break;
                }
                if (k % 20 == 0) {
                    Mix_PlayMusic(m, 0);
                    SDL_Delay(30);
                    Mix_HaltMusic();
                }
                Mix_FreeMusic(m);
            }
            SDL_Log("DECODE churn: %d opened and freed, %.2f ms each", k,
                    (double)(SDL_GetPerformanceCounter() - start) * 1000.0 / SDL_GetPerformanceFrequency() / (k ? k : 1));
        }
        SDL_free(data);
        SDL_Log("DECODE done");
        Mix_CloseAudio();
        Mix_Quit();
        SDL_Quit();
        return 0;
    }
    if (SDL_GetHintBoolean("BENCHDECODE_VORBIS_SWEEP", SDL_FALSE)) {
        static const int rates[] = { 22050, 32000, 44100, 48000 };
        static const int qualities[] = { -1, 0, 2, 5, 8, 10 };
        int r, c, q;
        for (r = 0; r < 4; ++r) {
            for (c = 1; c <= 2; ++c) {
                for (q = 0; q < 6; ++q) {
                    char name[64];
                    SDL_snprintf(name, sizeof(name), "sweep/s_%d_%d_q%d.ogg", rates[r], c, qualities[q]);
                    CompareDecoders(name, "sweep");
                }
            }
        }
        SDL_Log("DECODE done");
        Mix_CloseAudio();
        Mix_Quit();
        SDL_Quit();
        return 0;
    }
    if (SDL_GetHintBoolean("BENCHDECODE_OPUS_ONLY", SDL_FALSE)) {
        SDL_WaitThread(SDL_CreateThreadWithStackSize(RunOpusThread, "opus", 1024 * 1024, NULL), NULL);
        SDL_Log("DECODE done");
        Mix_CloseAudio();
        Mix_Quit();
        SDL_Quit();
        return 0;
    }
#ifdef __PS3__
    if (SDL_GetHintBoolean("BENCHDECODE_MODULES_ONLY", SDL_FALSE)) {
        SDL_WaitThread(SDL_CreateThreadWithStackSize(RunModulesThread, "modules", 1024 * 1024, NULL), NULL);
        SDL_Log("DECODE done");
        Mix_CloseAudio();
        Mix_Quit();
        SDL_Quit();
        return 0;
    }
    if (SDL_GetHintBoolean("BENCHDECODE_MOD_ONLY", SDL_FALSE)) {
        SDL_WaitThread(SDL_CreateThreadWithStackSize(RunModThread, "mod", 1024 * 1024, NULL), NULL);
        SDL_Log("DECODE done");
        Mix_CloseAudio();
        Mix_Quit();
        SDL_Quit();
        return 0;
    }
    if (SDL_GetHintBoolean("BENCHDECODE_MIDI_ONLY", SDL_FALSE)) {
        SDL_WaitThread(SDL_CreateThreadWithStackSize(RunMidiThread, "midi", 1024 * 1024, NULL), NULL);
        SDL_Log("DECODE done");
        Mix_CloseAudio();
        Mix_Quit();
        SDL_Quit();
        return 0;
    }
#endif
    if (SDL_GetHintBoolean("BENCHDECODE_FLAC_ONLY", SDL_FALSE)) {
        SDL_WaitThread(SDL_CreateThreadWithStackSize(RunFlacThread, "flac", 1024 * 1024, NULL), NULL);
        SDL_Log("DECODE done");
        Mix_CloseAudio();
        Mix_Quit();
        SDL_Quit();
        return 0;
    }
    if (SDL_GetHintBoolean("BENCHDECODE_VORBIS_ONLY", SDL_FALSE)) {
        if (LoadSource()) {
            Mix_SetPostMix(CaptureMix, NULL);
            RunVorbisPlayback();
            Mix_SetPostMix(NULL, NULL);
            SDL_FreeWAV((Uint8 *)source);
        }
        SDL_Log("DECODE done");
        Mix_CloseAudio();
        Mix_Quit();
        SDL_Quit();
        return 0;
    }

    RunClip("music.wav", "WAV 16 bit (no decoding)");
    RunClip("music.ogg", "Ogg Vorbis q5 (~160 kbit/s)");
    RunClip("music.mp3", "MP3 192 kbit/s");
    RunClip("music.mp2", "MP2 224 kbit/s");
    RunClip("music.opus", "Opus 128 kbit/s");
    RunOpusBreakdown();
    RunClip("music.flac", "FLAC");
    RunClip("music44.ogg", "Ogg Vorbis q5 44.1 kHz (+ resampling)");
    RunClip("music44.mp3", "MP3 192 kbit/s 44.1 kHz (+ resampling)");
    RunClip("music4.mod", "MOD 4 channels (modplug)");
    RunClip("music8.mod", "MOD 8 channels (modplug)");
#ifdef __PS3__
    RunLoad("music.mp3", "MP3 192 kbit/s");
    RunLoad("music.mp2", "MP2 224 kbit/s");
    RunLoad("music.ogg", "Ogg Vorbis q5");
    RunLoad("music_q10.ogg", "Ogg Vorbis q10");
    RunLoad("music_mono.ogg", "Ogg Vorbis q5 mono");
    RunLoad("music.opus", "Opus 128 kbit/s");
    RunLoad("music.flac", "FLAC");
#endif

    if (LoadSource()) {
        CheckClip("music.mp3", "MP3 192 kbit/s CBR", SDL_FALSE);
        CheckClip("music_vbr.mp3", "MP3 VBR", SDL_FALSE);
        CheckClip("music_noxing.mp3", "MP3 without a LAME header", SDL_FALSE);
        CheckClip("music_mono.mp3", "MP3 mono", SDL_TRUE);
        CheckClip("music22.mp3", "MP3 22.05 kHz (MPEG-2)", SDL_FALSE);
        CheckClip("music.mp2", "MP2 224 kbit/s", SDL_FALSE);
        CheckClip("music_mono.mp2", "MP2 mono", SDL_TRUE);
        CheckClip("music44.mp2", "MP2 44.1 kHz (length only)", SDL_FALSE);
        CheckClip("music24.mp2", "MP2 24 kHz (MPEG-2, not firmware)", SDL_FALSE);
        CheckClip("music.mp1", "MP1 (Layer I, not firmware)", SDL_FALSE);
        CheckClip("music.opus", "Opus 128 kbit/s", SDL_FALSE);
        CheckClip("music.ogg", "Ogg Vorbis q5", SDL_FALSE);
        CheckClip("music_q0.ogg", "Ogg Vorbis q0", SDL_FALSE);
        CheckClip("music_q10.ogg", "Ogg Vorbis q10", SDL_FALSE);
        CheckClip("music_mono.ogg", "Ogg Vorbis mono", SDL_TRUE);
        CheckClip("music44.ogg", "Ogg Vorbis 44.1 kHz (length only)", SDL_FALSE);
        CompareDecoders("music.ogg", "Ogg Vorbis q5");
        CompareDecoders("music_q0.ogg", "Ogg Vorbis q0");
        CompareDecoders("music_q10.ogg", "Ogg Vorbis q10");
        CompareDecoders("music_mono.ogg", "Ogg Vorbis mono");
        CompareDecoders("music44.ogg", "Ogg Vorbis 44.1 kHz");
        CompareDecoders("music_6ch.ogg", "Ogg Vorbis 5.1");
        CompareDecoders("music_8ch.ogg", "Ogg Vorbis 7.1");
        CompareDecoders("music_tiny.ogg", "Ogg Vorbis 0.05 s");
        CompareDecoders("music_chain.ogg", "Ogg Vorbis chained (PPU both)");
        CompareDecoders("music.flac", "FLAC");
        CheckClip("music.flac", "FLAC", SDL_FALSE);
        Mix_SetPostMix(CaptureMix, NULL);
        CheckSeek("music.mp3", 0.0);
        CheckSeek("music.mp3", 12.345);
        CheckSeek("music_vbr.mp3", 20.0);
        CheckLoop("music.mp3");
        CheckLoop("music_vbr.mp3");
        CheckSeek("music.opus", 12.345);
        CheckLoop("music.opus");
        CheckLoopRange("music_loop.opus", 480000, 960000);
        CheckTwoDecoders("music.mp3", "music_vbr.mp3");
        CheckSeek("music.mp2", 12.345);
        CheckTwoDecoders("music.mp2", "music.mp3");
        CheckTwoDecoders("music.mp3", "music.mp2");
        RunVorbisPlayback();
        CheckSeek("music.flac", 12.345);
        CheckLoopRange("music_loop.flac", 480000, 960000);
        Mix_SetPostMix(NULL, NULL);
        SDL_FreeWAV((Uint8 *)source);
    }

    SDL_Log("DECODE done");
    Mix_CloseAudio();
    Mix_Quit();
    SDL_Quit();
    return 0;
}
