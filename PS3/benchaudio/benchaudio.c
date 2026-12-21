/*
  Audio CPU benchmark for the console audio drivers.

  Times, in milliseconds of CPU per second of audio, what SDL does to the
  audio of a typical game before the driver gets it: converting and
  resampling it to the format the hardware plays, through an audio stream
  fed and drained in callback sized pieces the way an audio device does,
  and mixing sound effect channels with SDL_MixAudioFormat() the way
  SDL_mixer does.

  Each test runs with SDL_HINT_PS3_AUDIO_SPU (on the Xbox 360,
  SDL_HINT_XBOX360_AUDIO_VMX) off and on, and the results of the two are
  compared. Needs no input and quits when done;
  results go to the log.

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from the
  use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely.
*/
#include "SDL.h"

#define SECONDS        10
#define OUT_FREQ       48000
#define OUT_FORMAT     AUDIO_F32MSB
#define IN_CALLBACK    1024 /* frames a game's callback makes at a time */
#define MIX_CHANNELS   8
#define MIX_BLOCK      2048 /* frames SDL_mixer mixes at a time */

#ifdef __PS3__
#define ACCEL "SPU"
#else
#define ACCEL "VMX" /* Xbox 360 */
#endif

static int failures;

static double Ms(Uint64 ticks)
{
    return (double)ticks * 1000.0 / (double)SDL_GetPerformanceFrequency();
}

static void SetSPU(SDL_bool on)
{
    SDL_SetHint("SDL_PS3_AUDIO_SPU", on ? "1" : "0");
    SDL_SetHint("SDL_XBOX360_AUDIO_VMX", on ? "1" : "0");
}

/* Some sound: a tone with noise, so nothing is silent or constant */
static void FillSound(Uint8 *buf, int frames, SDL_AudioFormat format, int channels)
{
    SDL_AudioCVT cvt;
    float *f = (float *)SDL_malloc((size_t)frames * channels * sizeof(float));
    Uint32 seed = 1;
    int i;

    for (i = 0; i < frames * channels; ++i) {
        seed = seed * 1103515245u + 12345u;
        f[i] = 0.5f * SDL_sinf((float)i * 0.031f) + 0.1f * ((float)((seed >> 16) & 0xFFFF) / 65535.0f - 0.5f);
    }
    SDL_BuildAudioCVT(&cvt, AUDIO_F32SYS, (Uint8)channels, 44100, format, (Uint8)channels, 44100);
    cvt.len = frames * channels * (int)sizeof(float);
    cvt.buf = (Uint8 *)SDL_malloc((size_t)cvt.len * (cvt.len_mult > 1 ? cvt.len_mult : 1));
    SDL_memcpy(cvt.buf, f, cvt.len);
    if (cvt.needed) {
        SDL_ConvertAudio(&cvt);
    }
    SDL_memcpy(buf, cvt.buf, (size_t)frames * channels * SDL_AUDIO_BITSIZE(format) / 8);
    SDL_free(cvt.buf);
    SDL_free(f);
}

/* The largest difference between two runs' float output */
static float MaxDiff(const float *a, const float *b, int count)
{
    float max = 0.0f;
    int i;

    for (i = 0; i < count; ++i) {
        max = SDL_max(max, SDL_fabsf(a[i] - b[i]));
    }
    return max;
}

static void Report(const char *what, const char *name, double cpu_ms, double spu_ms, float diff, float allowed)
{
    const SDL_bool ok = (diff <= allowed);

    if (!ok) {
        ++failures;
    }
    SDL_Log("AUDIO %-7s %-40s CPU %6.2f ms, with " ACCEL " %6.2f ms per second of audio (%4.1fx); %s (max diff %g)",
            what, name, cpu_ms, spu_ms, cpu_ms / spu_ms, ok ? "ok" : "WRONG", diff);
}

/* Converts SECONDS of sound to the hardware format through an audio stream,
   into out, and returns the time per second of audio */
static double Convert(const Uint8 *in, int in_frames, SDL_AudioFormat format, int channels, int freq,
                      int out_channels, int out_freq, float *out, int out_bytes, int *got)
{
    const int frame_bytes = channels * SDL_AUDIO_BITSIZE(format) / 8;
    SDL_AudioStream *stream = SDL_NewAudioStream(format, (Uint8)channels, freq, OUT_FORMAT, (Uint8)out_channels, out_freq);
    const int block = 256 * out_channels * (int)sizeof(float);
    Uint64 start, ticks;
    int put = 0;

    *got = 0;
    if (!stream) {
        SDL_Log("AUDIO stream: %s", SDL_GetError());
        return 0.0;
    }
    start = SDL_GetPerformanceCounter();
    while (put < in_frames) {
        const int frames = SDL_min(IN_CALLBACK, in_frames - put);
        SDL_AudioStreamPut(stream, in + (size_t)put * frame_bytes, frames * frame_bytes);
        put += frames;
        while (SDL_AudioStreamAvailable(stream) >= block && *got + block <= out_bytes) {
            *got += SDL_AudioStreamGet(stream, (Uint8 *)out + *got, block);
        }
    }
    ticks = SDL_GetPerformanceCounter() - start;
    SDL_FreeAudioStream(stream);
    return Ms(ticks) / SECONDS;
}

static void RunConvert(const char *name, SDL_AudioFormat format, int channels, int freq, int out_channels, int out_freq)
{
    const int in_frames = freq * SECONDS;
    const int out_bytes = (out_freq * SECONDS + 4096) * out_channels * (int)sizeof(float);
    Uint8 *in = (Uint8 *)SDL_malloc((size_t)in_frames * channels * SDL_AUDIO_BITSIZE(format) / 8);
    float *cpu_out = (float *)SDL_calloc(1, (size_t)out_bytes);
    float *spu_out = (float *)SDL_calloc(1, (size_t)out_bytes);
    double cpu_ms, spu_ms;
    int cpu_got, spu_got;

    if (!in || !cpu_out || !spu_out) {
        SDL_Log("AUDIO out of memory");
        return;
    }
    FillSound(in, in_frames, format, channels);
    SetSPU(SDL_FALSE);
    cpu_ms = Convert(in, in_frames, format, channels, freq, out_channels, out_freq, cpu_out, out_bytes, &cpu_got);
    SetSPU(SDL_TRUE);
    spu_ms = Convert(in, in_frames, format, channels, freq, out_channels, out_freq, spu_out, out_bytes, &spu_got);
    if (cpu_got != spu_got) {
        SDL_Log("AUDIO convert %s: %d bytes on the CPU, %d with the " ACCEL, name, cpu_got, spu_got);
        ++failures;
    }
    Report("convert", name, cpu_ms, spu_ms, MaxDiff(cpu_out, spu_out, SDL_min(cpu_got, spu_got) / 4), 1e-5f);
    SDL_free(in);
    SDL_free(cpu_out);
    SDL_free(spu_out);
}

/* Mixes MIX_CHANNELS channels into blocks the way SDL_mixer does, with the
   source and destination offset by the given bytes, and returns the time per
   second of audio. The last block stays in mix. */
static double Mix(const Uint8 *sounds, Uint8 *mix, SDL_AudioFormat format, int block_bytes, int volume)
{
    const int blocks = OUT_FREQ * SECONDS * 2 * SDL_AUDIO_BITSIZE(format) / 8 / block_bytes;
    Uint64 start, ticks;
    int b, c;

    start = SDL_GetPerformanceCounter();
    for (b = 0; b < blocks; ++b) {
        SDL_memset(mix, 0, block_bytes);
        for (c = 0; c < MIX_CHANNELS; ++c) {
            SDL_MixAudioFormat(mix, sounds + (size_t)c * block_bytes, format, (Uint32)block_bytes, volume);
        }
    }
    ticks = SDL_GetPerformanceCounter() - start;
    return Ms(ticks) / SECONDS;
}

static void RunMix(const char *name, SDL_AudioFormat format, int src_offset, int dst_offset, int volume, int frames)
{
    const int frame_bytes = 2 * SDL_AUDIO_BITSIZE(format) / 8;
    const int block_bytes = frames * frame_bytes;
    Uint8 *sounds = (Uint8 *)SDL_malloc((size_t)block_bytes * MIX_CHANNELS + 64);
    Uint8 *cpu_mix = (Uint8 *)SDL_malloc((size_t)block_bytes + 64);
    Uint8 *spu_mix = (Uint8 *)SDL_malloc((size_t)block_bytes + 64);
    double cpu_ms, spu_ms;
    float diff = 0.0f;
    int i;

    if (!sounds || !cpu_mix || !spu_mix) {
        SDL_Log("AUDIO out of memory");
        return;
    }
    FillSound(sounds + src_offset, frames * MIX_CHANNELS, format, 2);
    /* Guard bytes around the destination, which mixing must not touch */
    SDL_memset(cpu_mix, 0x5A, (size_t)block_bytes + 64);
    SDL_memset(spu_mix, 0x5A, (size_t)block_bytes + 64);
    SetSPU(SDL_FALSE);
    cpu_ms = Mix(sounds + src_offset, cpu_mix + dst_offset, format, block_bytes, volume);
    SetSPU(SDL_TRUE);
    spu_ms = Mix(sounds + src_offset, spu_mix + dst_offset, format, block_bytes, volume);

    if (SDL_memcmp(cpu_mix, spu_mix, dst_offset) != 0 ||
        SDL_memcmp(cpu_mix + dst_offset + block_bytes, spu_mix + dst_offset + block_bytes, 64 - dst_offset) != 0) {
        SDL_Log("AUDIO mix %s: bytes around the destination changed", name);
        ++failures;
    }
    if (format == AUDIO_F32MSB) {
        float a, b;
        for (i = 0; i < block_bytes / 4; ++i) {
            SDL_memcpy(&a, cpu_mix + dst_offset + i * 4, 4);
            SDL_memcpy(&b, spu_mix + dst_offset + i * 4, 4);
            diff = SDL_max(diff, SDL_fabsf(a - b));
        }
        Report("mix", name, cpu_ms, spu_ms, diff, 1e-6f);
    } else {
        for (i = 0; i < block_bytes / 2; ++i) {
            Sint16 a, b;
            SDL_memcpy(&a, cpu_mix + dst_offset + i * 2, 2);
            SDL_memcpy(&b, spu_mix + dst_offset + i * 2, 2);
            diff = SDL_max(diff, (float)SDL_abs(a - b));
        }
        Report("mix", name, cpu_ms, spu_ms, diff, 0.0f); /* must be exact */
    }
    SDL_free(sounds);
    SDL_free(cpu_mix);
    SDL_free(spu_mix);
}

/* SDL_ConvertAudio() resamples a whole buffer at once, here offset bytes
   into a block of memory. Without resampling, each float must also be
   exactly its sample / 32768. */
static void RunCVT(const char *name, int channels, int freq, int out_freq, int offset)
{
    const int frames = freq * 2;
    Uint8 *blocks[2];
    float *results[2];
    Sint16 *samples = NULL;
    double ms[2];
    int len = 0, run, i, wrong = 0;

    for (run = 0; run < 2; ++run) {
        SDL_AudioCVT cvt;
        Uint64 start;

        SDL_BuildAudioCVT(&cvt, AUDIO_S16SYS, (Uint8)channels, freq, AUDIO_F32SYS, (Uint8)channels, out_freq);
        cvt.len = frames * channels * 2;
        blocks[run] = (Uint8 *)SDL_malloc((size_t)cvt.len * cvt.len_mult + 16);
        cvt.buf = blocks[run] + offset;
        FillSound(cvt.buf, frames, AUDIO_S16SYS, channels);
        if (run == 0 && freq == out_freq) {
            samples = (Sint16 *)SDL_malloc((size_t)frames * channels * sizeof(Sint16));
            SDL_memcpy(samples, cvt.buf, (size_t)frames * channels * sizeof(Sint16));
        }
        SetSPU(run == 1);
        start = SDL_GetPerformanceCounter();
        SDL_ConvertAudio(&cvt);
        ms[run] = Ms(SDL_GetPerformanceCounter() - start) / 2.0;
        results[run] = (float *)cvt.buf;
        len = cvt.len_cvt;
    }
    Report("cvt", name, ms[0], ms[1], MaxDiff(results[0], results[1], len / 4), 1e-5f);
    if (samples) {
        for (run = 0; run < 2; ++run) {
            for (i = 0; i < frames * channels; ++i) {
                wrong += (results[run][i] != (float)samples[i] / 32768.0f);
            }
        }
        if (len != frames * channels * (int)sizeof(float) || wrong) {
            SDL_Log("AUDIO cvt     %s: WRONG, %d floats aren't sample / 32768, %d bytes", name, wrong, len);
            ++failures;
        }
        SDL_free(samples);
    }
    SDL_free(blocks[0]);
    SDL_free(blocks[1]);
}

/* Buffers on the stack, which SPUs can't reach: these have to be done on
   the PPU rather than crash the SPU */
static void RunStack(void)
{
    Uint8 sound[4096], mix[4096], expected[4096];
    Uint8 cvt_buf[4096 * 4];
    SDL_AudioCVT cvt;

    FillSound(sound, 1024, AUDIO_S16MSB, 2);
    SDL_memset(mix, 0, sizeof(mix));
    SDL_memset(expected, 0, sizeof(expected));
    SetSPU(SDL_FALSE);
    SDL_MixAudioFormat(expected, sound, AUDIO_S16MSB, sizeof(sound), 77);
    SetSPU(SDL_TRUE);
    SDL_MixAudioFormat(mix, sound, AUDIO_S16MSB, sizeof(sound), 77);
    if (SDL_memcmp(mix, expected, sizeof(mix)) != 0) {
        SDL_Log("AUDIO mix from the stack: WRONG RESULT");
        ++failures;
    } else {
        SDL_Log("AUDIO mix from the stack: ok");
    }

    SDL_BuildAudioCVT(&cvt, AUDIO_S16SYS, 2, 22050, AUDIO_F32SYS, 2, 48000);
    cvt.len = 1024;
    cvt.buf = cvt_buf;
    FillSound(cvt.buf, 256, AUDIO_S16SYS, 2);
    SDL_ConvertAudio(&cvt);
    SDL_Log("AUDIO resample on the stack: ok, %d bytes", cvt.len_cvt);
}

/* A real device: SDL resamples on its audio thread, and the callback mixes,
   while the main thread mixes too, so the two take turns with the SPU */
static int callbacks;
static Uint8 device_sounds[4][4096];

static void SDLCALL DeviceCallback(void *userdata, Uint8 *stream, int len)
{
    int c;

    SDL_memset(stream, 0, len);
    for (c = 0; c < 4; ++c) {
        SDL_MixAudioFormat(stream, device_sounds[c], AUDIO_S16MSB, (Uint32)SDL_min(len, (int)sizeof(device_sounds[c])), SDL_MIX_MAXVOLUME / 4);
    }
    ++callbacks;
}

static void RunDevice(void)
{
    SDL_AudioSpec want, have;
    SDL_AudioDeviceID dev;
    Uint64 start;
    int c;

    SDL_zero(want);
    want.freq = 44100;
    want.format = AUDIO_S16MSB;
    want.channels = 2;
    want.samples = 1024;
    want.callback = DeviceCallback;
    for (c = 0; c < 4; ++c) {
        FillSound(device_sounds[c], (int)sizeof(device_sounds[c]) / 4, AUDIO_S16MSB, 2);
    }
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) < 0 || (dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0)) == 0) {
        SDL_Log("AUDIO device: %s", SDL_GetError());
        ++failures;
        return;
    }
    SDL_PauseAudioDevice(dev, 0);
    start = SDL_GetTicks64();
    while (SDL_GetTicks64() - start < 3000) {
        RunMix("8 channels S16MSB while playing", AUDIO_S16MSB, 0, 0, 64, MIX_BLOCK);
    }
    SDL_CloseAudioDevice(dev);
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    SDL_Log("AUDIO device %d Hz, %d callbacks in about 3 seconds (%d expected)", have.freq, callbacks, have.freq * 3 / have.samples);
    if (callbacks < have.freq * 2 / have.samples) {
        ++failures;
    }
}

/* How much a busy thread on the PPU's other hardware thread gets done while
   this one mixes or resamples: while it waits for the SPU, this thread
   should sleep or, for short jobs, spin at low priority */
static SDL_atomic_t sibling_stop;
static volatile Uint32 sibling_count;

static int SDLCALL Sibling(void *unused)
{
    /* Independent integer work, which needs the issue slots */
    Uint32 a = 1, b = 2, c = 3, d = 4, n = 0;

    (void)unused;
    while (!SDL_AtomicGet(&sibling_stop)) {
        int k;
        for (k = 0; k < 256; ++k) {
            a ^= a << 13; b ^= b >> 7; c ^= c << 17; d ^= d >> 5;
            a += b; c += d; b ^= c; d ^= a;
        }
        sibling_count = ++n;
    }
    return (int)(a ^ b ^ c ^ d);
}

#define SIBLING_MS 2000

typedef enum
{
    SIBLING_IDLE,
    SIBLING_BUSY,
    SIBLING_MIX,
    SIBLING_RESAMPLE
} SiblingWork;

/* Does the work for SIBLING_MS; returns how many pieces of it were done */
static int SiblingWorkFor(SiblingWork work, Uint8 *a, Uint8 *b, SDL_AudioStream *stream, float *out)
{
    const Uint64 start = SDL_GetTicks64();
    volatile Uint32 spin = 0;
    int done = 0;

    if (work == SIBLING_IDLE) {
        SDL_Delay(SIBLING_MS);
        return 0;
    }
    while (SDL_GetTicks64() - start < SIBLING_MS) {
        if (work == SIBLING_BUSY) {
            int k;
            for (k = 0; k < 100000; ++k) {
                ++spin;
            }
        } else if (work == SIBLING_MIX) {
            SDL_MixAudioFormat(a, b, AUDIO_S16MSB, MIX_BLOCK * 4, 96); /* SDL_mixer's chunk: 2048 stereo frames */
        } else {
            SDL_AudioStreamPut(stream, b, IN_CALLBACK * 4);
            while (SDL_AudioStreamAvailable(stream) >= 1024 * 2 * (int)sizeof(float)) {
                SDL_AudioStreamGet(stream, out, 1024 * 2 * (int)sizeof(float));
            }
        }
        ++done;
    }
    return done;
}

static void RunSibling(const char *name, SiblingWork work, SDL_bool spu, double idle_rate, double *rate)
{
    Uint8 *a = (Uint8 *)SDL_calloc(1, MIX_BLOCK * 4);
    Uint8 *b = (Uint8 *)SDL_malloc(MIX_BLOCK * 4);
    float *out = (float *)SDL_malloc(1024 * 2 * sizeof(float));
    SDL_AudioStream *stream = SDL_NewAudioStream(AUDIO_S16MSB, 2, 44100, AUDIO_F32MSB, 2, OUT_FREQ);
    SDL_Thread *thread;
    Uint32 before;
    Uint64 start;
    int done;

    FillSound(b, MIX_BLOCK, AUDIO_S16MSB, 2);
    SetSPU(spu);
    SDL_AtomicSet(&sibling_stop, 0);
    thread = SDL_CreateThread(Sibling, "sibling", NULL);
    SDL_Delay(100);
    before = sibling_count;
    start = SDL_GetPerformanceCounter();
    done = SiblingWorkFor(work, a, b, stream, out);
    *rate = (double)(sibling_count - before) / Ms(SDL_GetPerformanceCounter() - start);
    SDL_AtomicSet(&sibling_stop, 1);
    SDL_WaitThread(thread, NULL);
    if (idle_rate > 0.0) {
        SDL_Log("AUDIO sibling %-36s other thread %5.1f%% of idle, this one %6.1f pieces/s",
                name, *rate * 100.0 / idle_rate, done * 1000.0 / SIBLING_MS);
    }
    SDL_FreeAudioStream(stream);
    SDL_free(out);
    SDL_free(b);
    SDL_free(a);
}

static void RunSiblings(void)
{
    double idle, rate;

    RunSibling("idle", SIBLING_IDLE, SDL_FALSE, 0.0, &idle);
    SDL_Log("AUDIO sibling idle: %.0f pieces per ms", idle);
    RunSibling("this thread busy too", SIBLING_BUSY, SDL_FALSE, idle, &rate);
    RunSibling("mixing on the PPU", SIBLING_MIX, SDL_FALSE, idle, &rate);
    RunSibling("mixing on the SPU (spinning)", SIBLING_MIX, SDL_TRUE, idle, &rate);
    RunSibling("resampling on the PPU", SIBLING_RESAMPLE, SDL_FALSE, idle, &rate);
    RunSibling("resampling on the SPU (sleeping)", SIBLING_RESAMPLE, SDL_TRUE, idle, &rate);
}

int main(int argc, char *argv[])
{
    if (SDL_Init(0) < 0) {
        SDL_Log("AUDIO SDL_Init failed: %s", SDL_GetError());
        return 1;
    }
    SDL_Log("AUDIO output %d Hz float, %d seconds each", OUT_FREQ, SECONDS);
    if (argc > 1 && SDL_strcmp(argv[1], "sibling") == 0) {
        RunSiblings();
        SDL_Log("AUDIO done");
        SDL_Quit();
        return 0;
    }

    /* SDL_OpenAudio() games keep their own format and rate */
    RunConvert("S16LSB 44100 Hz stereo (resampled)", AUDIO_S16LSB, 2, 44100, 2, OUT_FREQ);
    RunConvert("S16MSB 44100 Hz stereo (resampled)", AUDIO_S16MSB, 2, 44100, 2, OUT_FREQ);
    RunConvert("S16LSB 22050 Hz stereo (resampled)", AUDIO_S16LSB, 2, 22050, 2, OUT_FREQ);
    RunConvert("S16LSB 22050 Hz mono (resampled)", AUDIO_S16LSB, 1, 22050, 2, OUT_FREQ);
    RunConvert("U8 11025 Hz mono (resampled)", AUDIO_U8, 1, 11025, 2, OUT_FREQ);
    RunConvert("F32LSB 44100 Hz stereo (resampled)", AUDIO_F32LSB, 2, 44100, 2, OUT_FREQ);
    RunConvert("S16MSB 32000 Hz 5.1 (resampled)", AUDIO_S16MSB, 6, 32000, 6, OUT_FREQ);
    RunConvert("S16MSB 44100 Hz 7.1 (resampled)", AUDIO_S16MSB, 8, 44100, 8, OUT_FREQ);
    RunConvert("S16MSB 44100 Hz 3 channels (resampled)", AUDIO_S16MSB, 3, 44100, 3, OUT_FREQ);
    RunConvert("S16MSB 22050 Hz 4 channels (resampled)", AUDIO_S16MSB, 4, 22050, 4, OUT_FREQ);
    RunConvert("S16MSB 32000 Hz 5 channels (resampled)", AUDIO_S16MSB, 5, 32000, 5, OUT_FREQ);
    RunConvert("S16MSB 44100 Hz 7 channels (resampled)", AUDIO_S16MSB, 7, 44100, 7, OUT_FREQ);
    RunConvert("S16MSB 96000 Hz stereo (downsampled)", AUDIO_S16MSB, 2, 96000, 2, OUT_FREQ);
    RunConvert("S16MSB 48000 Hz stereo to 22050 Hz", AUDIO_S16MSB, 2, 48000, 2, 22050);
    RunConvert("S16MSB 192000 Hz stereo to 8000 Hz", AUDIO_S16MSB, 2, 192000, 2, 8000);
    RunConvert("S16MSB 192000 Hz mono to 8000 Hz", AUDIO_S16MSB, 1, 192000, 1, 8000);
    RunConvert("S16MSB 192000 Hz 5.1 to 8000 Hz", AUDIO_S16MSB, 6, 192000, 6, 8000);
    RunConvert("S16MSB 384000 Hz mono to 4000 Hz (PPU)", AUDIO_S16MSB, 1, 384000, 1, 4000);
    RunConvert("S16MSB 44056 Hz stereo (odd rate)", AUDIO_S16MSB, 2, 44056, 2, OUT_FREQ);
    /* SDL_mixer lets the rate change, so only the format is converted */
    RunConvert("S16MSB 48000 Hz stereo (format only)", AUDIO_S16MSB, 2, 48000, 2, OUT_FREQ);

    RunCVT("S16 44100 Hz stereo to 48000 Hz", 2, 44100, 48000, 0);
    RunCVT("S16 22050 Hz mono to 44100 Hz", 1, 22050, 44100, 0);
    RunCVT("S16 44100 Hz stereo, 4 bytes in", 2, 44100, 48000, 4);
    RunCVT("S16 44100 Hz stereo, 8 bytes in", 2, 44100, 48000, 8);
    RunCVT("S16 22050 Hz mono, 4 bytes in", 1, 22050, 48000, 4);
    RunCVT("S16 22050 Hz mono, 12 bytes in", 1, 22050, 48000, 12);
    RunCVT("S16 22050 Hz 4 channels, 4 bytes in", 4, 22050, 48000, 4);
    RunCVT("S16 44100 Hz 7.1, 8 bytes in", 8, 44100, 48000, 8);
    RunCVT("S16 32000 Hz 5.1, 12 bytes in", 6, 32000, 48000, 12);
    RunCVT("S16 48000 Hz stereo, format only", 2, 48000, 48000, 0);
    RunCVT("S16 48000 Hz stereo, format only, 4 in", 2, 48000, 48000, 4);
    RunCVT("S16 44101 Hz mono, format only", 1, 44101, 44101, 0);

    RunMix("8 channels S16MSB (SDL_mixer default)", AUDIO_S16MSB, 0, 0, SDL_MIX_MAXVOLUME * 3 / 4, MIX_BLOCK);
    RunMix("8 channels S16MSB full volume", AUDIO_S16MSB, 0, 0, SDL_MIX_MAXVOLUME, MIX_BLOCK);
    RunMix("8 channels S16MSB unaligned", AUDIO_S16MSB, 6, 10, 77, MIX_BLOCK);
    RunMix("8 channels S16MSB unaligned 2", AUDIO_S16MSB, 14, 2, 1, MIX_BLOCK - 3);
    RunMix("8 channels S16MSB 1024 frames", AUDIO_S16MSB, 0, 0, 96, 1024);
    RunMix("8 channels S16MSB 256 frames", AUDIO_S16MSB, 0, 0, 96, 256);
    RunMix("8 channels F32MSB", AUDIO_F32MSB, 0, 0, SDL_MIX_MAXVOLUME * 3 / 4, MIX_BLOCK);
    RunMix("8 channels F32MSB unaligned", AUDIO_F32MSB, 4, 12, 50, MIX_BLOCK - 1);

    RunStack();
    RunDevice();
    /* The SPU starts again after the audio subsystem quit */
    RunMix("8 channels S16MSB after quitting", AUDIO_S16MSB, 0, 0, 64, MIX_BLOCK);

    SDL_Log("AUDIO %d failures", failures);
    SDL_Log("AUDIO done");
    SDL_Quit();
    return 0;
}
