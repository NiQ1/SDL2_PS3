/*
  Music decoding CPU benchmark for the console ports of SDL_mixer.

  Times, in milliseconds of CPU per second of audio, how long SDL_mixer's
  decoders take to decode test clips into the mixer's format, the way it
  decodes music while playing. Mix_LoadWAV() decodes a whole clip through
  the same decoders, a mixer block at a time. The clips are read into memory
  first, so file access isn't timed.

  Opus is also split into libopus and opusfile's conversion. MP3, MP2 and
  Opus decoding are checked against the source WAV (alignment, length, duration,
  and seeking and looping while playing through the audio device, with loop
  tags too), and their PPU load is measured.

  The clips (30 seconds of stereo tones and noise at 48 kHz, plus some at
  other rates and settings, and generated 4 and 8 channel MODs) are made on
  the host and go in benchdecode/ next to the program. Needs no input and
  quits when done; results go to the log. Arguments of the form NAME=VALUE
  set hints, such as SDL_MIXER_PS3_SPU_DECODING=0.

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
    while (capture_frames < capture_max) {
        SDL_Delay(10);
    }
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
    while (capture_frames < capture_max) {
        SDL_Delay(10);
    }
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
    while (capture_frames < 4800) {
        SDL_Delay(1);
    }
    {
        const Uint64 start = SDL_GetPerformanceCounter();
        chunk = Mix_LoadWAV_RW(SDL_RWFromConstMem(chunk_data, (int)chunk_size), 1);
        load_ms = (double)(SDL_GetPerformanceCounter() - start) * 1000.0 / (double)SDL_GetPerformanceFrequency();
    }
    SDL_Log("DECODE %-12s %-38s loaded in %.0f ms while %.2f s of music played", chunk_name, "effect loaded during music",
            load_ms, capture_frames / 48000.0);
    while (capture_frames < capture_max) {
        SDL_Delay(10);
    }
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

int main(int argc, char *argv[])
{
    int freq, channels, i;
    Uint16 format;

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
    RunLoad("music.ogg", "Ogg Vorbis q5 (for comparison)");
    RunLoad("music.opus", "Opus 128 kbit/s");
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
        Mix_SetPostMix(NULL, NULL);
        SDL_FreeWAV((Uint8 *)source);
    }

    SDL_Log("DECODE done");
    Mix_CloseAudio();
    Mix_Quit();
    SDL_Quit();
    return 0;
}
