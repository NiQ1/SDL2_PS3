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

#ifdef MUSIC_MP3_PS3ADEC

/* MP3 and MP2 playback with the PS3 firmware's audio decoders (libadec,
   loaded as system modules), which decode on an SPU. It runs in SDL's SPURS instance
   (SDL_PS3AcquireSPURS()), sharing the SPU with SDL's own audio work.

   The decoder takes one MPEG frame at a time, so the frames are found here.
   Their positions are remembered as they're found, for seeking. A LAME or
   Xing header in the first frame gives the length, and the encoder delay and
   padding, which are trimmed so that the audio starts and ends where it was
   encoded, the way gapless decoders do. A few frames are decoded ahead.

   Layer II (MP2) goes to the firmware's MPEG-2 BC decoder, which gives
   float samples and adds no delay. It doesn't take Layer I or the MPEG-2
   half sample rates. Each decoder's module is loaded the first time music
   uses it, and kept until Mix_Quit().

   Only MPEG-1 Layer II and III streams (32, 44.1 and 48 kHz) are taken;
   others are left to the next MP3 decoder, as is everything when the hint
   SDL_MIXER_PS3_SPU_DECODING is "0". */

#include "music_ps3adec.h"
#include "mp3utils.h"

#include "SDL_hints.h"
#include "SDL_system.h"

#include <stdlib.h>
#include <cell/sysmodule.h>
#include <cell/spurs.h>
#include <cell/codec/adec.h>
#include <cell/codec/mp3_adapter.h>
#include <cell/codec/mpegbc_adapter.h>

#define ADEC_FRAME_SAMPLES 1152 /* per MPEG-1 Layer II or III frame */
#define ADEC_DECODER_DELAY 529  /* samples the MP3 decoder adds before the audio */
#define ADEC_MAX_FRAME     2048 /* bytes; 1729 at most (Layer II) */
#define ADEC_AHEAD         3    /* frames given to the decoder ahead of time */
#define ADEC_PREROLL       2    /* frames decoded before the target of a seek */
#define ADEC_TIMEOUT       2000 /* ms to wait for the decoder before giving up */
#define ADEC_SPURS_PRIORITY 2   /* SPURS priority, after SDL's audio mixing */
#define ADEC_PPU_PRIORITY  500  /* as SDL's audio thread, which waits for it */
#define ADEC_HEADER_MASK   0xFFFE0C00 /* sync, version, layer and sample rate */

typedef struct
{
    int layer;     /* 2 or 3 */
    int freq;
    int channels;
    int length;    /* bytes */
    int side_info; /* bytes after the header (and CRC), in Layer III */
} FrameInfo;

typedef struct
{
    struct mp3file_t file;
    int freesrc;
    int play_count;
    int volume;
    Mix_MusicMetaTags tags;
    SDL_AudioStream *stream;

    /* The stream */
    Uint32 header;     /* of the first frame */
    int layer;
    int freq;
    int channels;
    Uint32 skip_start; /* samples of delay at the start */
    Sint64 total;      /* samples after trimming, or -1 if not known yet */
    Sint64 *index;     /* where each audio frame starts in the file */
    int index_count;
    int index_size;
    Sint64 scan_pos;   /* where to look for the next frame to index */
    SDL_bool index_done;

    /* The decoder */
    struct CellSpurs *spurs;
    SDL_bool module_loaded;
    void *work;
    CellAdecHandle handle;
    SDL_bool opened;
    SDL_sem *pcm_out;
    SDL_sem *seq_done;
    Uint8 *au[ADEC_AHEAD]; /* frames being decoded */
    int au_next;
    int queued;           /* frames sent whose audio hasn't been taken */
    int next_frame;       /* the next frame to send */
    SDL_bool end_of_frames;
    int sample_size;      /* bytes in a decoded sample of one channel */
    Uint8 *pcm;           /* one frame of output */
    Sint64 position;      /* samples given out since the start */
    Uint32 discard;       /* samples still to drop before giving any out */
} ADEC_Music;

/* The decoders' modules, for Layer II and Layer III, are loaded the first
   time music uses them, and kept until Mix_Quit() (or until the last music
   using them is freed after that), as SDL_mixer keeps the libraries it
   loads: a game that needed one once will most likely need it again, and
   loading a module takes a while */
static const uint16_t decoder_modules[2] = { CELL_SYSMODULE_ADEC_M2BC, CELL_SYSMODULE_ADEC_MP3 };
static SDL_SpinLock module_lock;
static int module_users[2];
static SDL_bool module_kept[2];

static int UseModule(int layer)
{
    const int i = layer - 2;
    int result = 0;

    SDL_AtomicLock(&module_lock);
    if (module_users[i] == 0 && cellSysmoduleLoadModule(decoder_modules[i]) != CELL_OK) {
        result = Mix_SetError("music_ps3adec: couldn't load the %s decoder module", (layer == 2) ? "MP2" : "MP3");
    } else {
        ++module_users[i];
        if (!module_kept[i]) {
            module_kept[i] = SDL_TRUE;
            ++module_users[i];
        }
    }
    SDL_AtomicUnlock(&module_lock);
    return result;
}

static void DoneWithModule(int layer)
{
    const int i = layer - 2;

    SDL_AtomicLock(&module_lock);
    if (--module_users[i] == 0) {
        cellSysmoduleUnloadModule(decoder_modules[i]);
    }
    SDL_AtomicUnlock(&module_lock);
}

/* Mix_Quit(): the modules are unloaded now, or when the last music using
   them is freed */
static void ADEC_Unload(void)
{
    int layer;

    for (layer = 2; layer <= 3; ++layer) {
        SDL_bool kept;

        SDL_AtomicLock(&module_lock);
        kept = module_kept[layer - 2];
        module_kept[layer - 2] = SDL_FALSE;
        SDL_AtomicUnlock(&module_lock);
        if (kept) {
            DoneWithModule(layer);
        }
    }
}

static SDL_bool ParseHeader(Uint32 h, FrameInfo *info)
{
    static const Uint16 kbps[2][15] = {
        { 0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384 }, /* Layer II */
        { 0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320 }  /* Layer III */
    };
    static const int rates[3] = { 44100, 48000, 32000 };
    const Uint32 layer = (h >> 17) & 3; /* 2 is Layer II, 1 is Layer III */
    const Uint32 bitrate = (h >> 12) & 15;
    const Uint32 rate = (h >> 10) & 3;

    if ((h & 0xFFE00000) != 0xFFE00000 ||
        ((h >> 19) & 3) != 3 || /* MPEG-1 */
        (layer != 1 && layer != 2) ||
        bitrate == 0 || bitrate == 15 || /* free format isn't supported */
        rate == 3 || (h & 3) == 2) {
        return SDL_FALSE;
    }
    info->layer = (layer == 2) ? 2 : 3;
    info->freq = rates[rate];
    info->channels = (((h >> 6) & 3) == 3) ? 1 : 2;
    info->length = (int)(144000 * kbps[layer == 1][bitrate] / info->freq + ((h >> 9) & 1));
    info->side_info = (info->channels == 1 ? 17 : 32) + ((h & 0x10000) ? 0 : 2);
    return SDL_TRUE;
}

static SDL_bool SameStream(const ADEC_Music *music, Uint32 h)
{
    FrameInfo info;

    return ((h & ADEC_HEADER_MASK) == (music->header & ADEC_HEADER_MASK) &&
            ParseHeader(h, &info) && info.channels == music->channels);
}

static Uint32 ReadBE32(const Uint8 *p)
{
    return ((Uint32)p[0] << 24) | ((Uint32)p[1] << 16) | ((Uint32)p[2] << 8) | p[3];
}

/* Reads the header at pos; returns 0 at the end of the file */
static Uint32 ReadHeaderAt(ADEC_Music *music, Sint64 pos)
{
    Uint8 b[4];

    if (MP3_RWseek(&music->file, pos, RW_SEEK_SET) != pos || MP3_RWread(&music->file, b, 1, 4) != 4) {
        return 0;
    }
    return ReadBE32(b);
}

/* Finds frames until there are count of them, or there are no more */
static void IndexFrames(ADEC_Music *music, int count)
{
    while (music->index_count < count && !music->index_done) {
        const Uint32 h = ReadHeaderAt(music, music->scan_pos);
        FrameInfo info;

        if (SameStream(music, h) && ParseHeader(h, &info) &&
            music->scan_pos + info.length <= music->file.length) {
            if (music->index_count == music->index_size) {
                const int size = music->index_size ? music->index_size * 2 : 1024;
                Sint64 *index = (Sint64 *)SDL_realloc(music->index, size * sizeof(Sint64));
                if (!index) {
                    music->index_done = SDL_TRUE;
                    break;
                }
                music->index = index;
                music->index_size = size;
            }
            music->index[music->index_count++] = music->scan_pos;
            music->scan_pos += info.length;
        } else {
            /* Not a frame of this stream: look for the next one */
            Uint8 buf[1024];
            size_t got, i;
            SDL_bool found = SDL_FALSE;

            if (MP3_RWseek(&music->file, music->scan_pos + 1, RW_SEEK_SET) < 0) {
                music->index_done = SDL_TRUE;
                break;
            }
            got = MP3_RWread(&music->file, buf, 1, sizeof(buf));
            if (got < 4) {
                music->index_done = SDL_TRUE;
                break;
            }
            for (i = 0; i + 4 <= got; ++i) {
                if (buf[i] == 0xFF && SameStream(music, ReadBE32(buf + i))) {
                    found = SDL_TRUE;
                    break;
                }
            }
            music->scan_pos += found ? 1 + (Sint64)i : (Sint64)got - 3;
        }
    }
}

/* Looks at the first frame for a Xing/Info (with a LAME extension) or VBRI
   header, which isn't audio. Returns SDL_TRUE if the frame is one. */
static SDL_bool ReadInfoFrame(ADEC_Music *music, const Uint8 *frame, const FrameInfo *info)
{
    const Uint8 *p = frame + 4 + info->side_info;

    if (info->length >= 4 + info->side_info + 120 &&
        (SDL_memcmp(p, "Xing", 4) == 0 || SDL_memcmp(p, "Info", 4) == 0)) {
        const Uint32 flags = ReadBE32(p + 4);
        const Uint8 *q = p + 8;
        Sint64 frames = -1;

        if (flags & 1) {
            frames = ReadBE32(q);
            q += 4;
        }
        if (flags & 2) {
            q += 4; /* bytes */
        }
        if (flags & 4) {
            q += 100; /* table of contents */
        }
        if (flags & 8) {
            q += 4; /* quality */
        }
        /* The LAME extension (also written by other encoders, as Lavc...) */
        if (q + 24 <= frame + info->length &&
            SDL_isalpha(q[0]) && SDL_isalpha(q[1]) && SDL_isalpha(q[2]) && SDL_isalpha(q[3])) {
            const Uint32 delay = ((Uint32)q[21] << 4) | (q[22] >> 4);
            const Uint32 padding = (((Uint32)q[22] & 15) << 8) | q[23];

            music->skip_start = delay + ADEC_DECODER_DELAY;
            if (frames >= 0 && (Sint64)delay + padding < frames * ADEC_FRAME_SAMPLES) {
                music->total = frames * ADEC_FRAME_SAMPLES - delay - padding;
            }
        } else {
            music->skip_start = ADEC_DECODER_DELAY;
            if (frames >= 0) {
                music->total = frames * ADEC_FRAME_SAMPLES;
            }
        }
        return SDL_TRUE;
    }

    p = frame + 4 + 32;
    if (info->length >= 4 + 32 + 18 && SDL_memcmp(p, "VBRI", 4) == 0) {
        music->skip_start = ADEC_DECODER_DELAY;
        music->total = (Sint64)ReadBE32(p + 14) * ADEC_FRAME_SAMPLES;
        return SDL_TRUE;
    }
    return SDL_FALSE;
}

/* Finds the first frame: a header followed by another of the same stream */
static Sint64 FindFirstFrame(ADEC_Music *music, Uint32 *header)
{
    Uint8 buf[4096];
    Sint64 base = 0;

    while (base < music->file.length && base < 256 * 1024) {
        size_t got, i;

        if (MP3_RWseek(&music->file, base, RW_SEEK_SET) != base) {
            break;
        }
        got = MP3_RWread(&music->file, buf, 1, sizeof(buf));
        if (got < 4) {
            break;
        }
        for (i = 0; i + 4 <= got; ++i) {
            const Uint32 h = ReadBE32(buf + i);
            const Sint64 pos = base + (Sint64)i;
            FrameInfo info;

            if (buf[i] == 0xFF && ParseHeader(h, &info) && pos + info.length <= music->file.length) {
                const Uint32 next = (pos + info.length < music->file.length) ? ReadHeaderAt(music, pos + info.length) : h;
                if ((next & ADEC_HEADER_MASK) == (h & ADEC_HEADER_MASK)) {
                    *header = h;
                    return pos;
                }
            }
        }
        base += (Sint64)got - 3;
    }
    return -1;
}

static int32_t ADEC_Callback(CellAdecHandle handle, CellAdecMsgType type, int32_t data, void *arg)
{
    ADEC_Music *music = (ADEC_Music *)arg;

    (void)handle;
    (void)data;
    switch (type) {
    case CELL_ADEC_MSG_TYPE_PCMOUT:
        /* Every frame gives one of these, even a broken one, which also
           gives CELL_ADEC_MSG_TYPE_ERROR and has no audio */
        SDL_SemPost(music->pcm_out);
        break;
    case CELL_ADEC_MSG_TYPE_SEQDONE:
        SDL_SemPost(music->seq_done);
        break;
    default:
        break;
    }
    return 0;
}

static int StartSequence(ADEC_Music *music)
{
    CellAdecParamMP3 mp3;
    CellAdecParamMpmc mp2;
    void *param;

    if (music->layer == 2) {
        SDL_zero(mp2);
        mp2.channelNumber = 2; /* no multichannel extension; it's downmixed */
        param = &mp2;
    } else {
        mp3.bw_pcm = MP3_BW_16BIT;
        param = &mp3;
    }
    if (cellAdecStartSeq(music->handle, param) != CELL_OK) {
        return Mix_SetError("music_ps3adec: cellAdecStartSeq() failed");
    }
    return 0;
}

/* Waits for the next decoded frame and puts its audio in music->pcm.
   Returns the number of samples, 0 if the frame gave none, or -1. */
static int ReceiveFrame(ADEC_Music *music)
{
    const CellAdecPcmItem *item;
    int samples;

    if (SDL_SemWaitTimeout(music->pcm_out, ADEC_TIMEOUT) != 0) {
        return Mix_SetError("music_ps3adec: the decoder stopped answering");
    }
    --music->queued;
    if (cellAdecGetPcmItem(music->handle, &item) != CELL_OK) {
        return Mix_SetError("music_ps3adec: no audio from the decoder");
    }
    samples = (int)(item->size / (music->sample_size * music->channels));
    if (samples > ADEC_FRAME_SAMPLES) {
        samples = ADEC_FRAME_SAMPLES;
    }
    if (cellAdecGetPcm(music->handle, music->pcm) != CELL_OK) {
        return 0;
    }
    return samples;
}

/* Gives the decoder frames until it has ADEC_AHEAD of them */
static int SendFrames(ADEC_Music *music)
{
    while (music->queued < ADEC_AHEAD && !music->end_of_frames) {
        Uint8 *au = music->au[music->au_next];
        CellAdecAuInfo info;
        FrameInfo frame;
        Uint32 h;

        IndexFrames(music, music->next_frame + 1);
        if (music->next_frame >= music->index_count) {
            music->end_of_frames = SDL_TRUE;
            break;
        }
        h = ReadHeaderAt(music, music->index[music->next_frame]);
        if (!ParseHeader(h, &frame) || frame.length > ADEC_MAX_FRAME ||
            MP3_RWseek(&music->file, music->index[music->next_frame], RW_SEEK_SET) < 0 ||
            MP3_RWread(&music->file, au, 1, (size_t)frame.length) != (size_t)frame.length) {
            music->end_of_frames = SDL_TRUE;
            break;
        }
        SDL_zero(info);
        info.startAddr = au;
        info.size = (uint32_t)frame.length;
        info.pts.lower = CELL_ADEC_PTS_INVALID;
        info.pts.upper = CELL_ADEC_PTS_INVALID;
        if (cellAdecDecodeAu(music->handle, &info) != CELL_OK) {
            return Mix_SetError("music_ps3adec: cellAdecDecodeAu() failed");
        }
        music->au_next = (music->au_next + 1) % ADEC_AHEAD;
        ++music->queued;
        ++music->next_frame;
    }
    return 0;
}

/* Drops the frames being decoded and starts the decoder afresh */
static int ResetDecoder(ADEC_Music *music)
{
    while (music->queued > 0) {
        if (ReceiveFrame(music) < 0) {
            return -1;
        }
    }
    cellAdecEndSeq(music->handle);
    if (SDL_SemWaitTimeout(music->seq_done, ADEC_TIMEOUT) != 0) {
        return Mix_SetError("music_ps3adec: the decoder didn't finish");
    }
    while (SDL_SemTryWait(music->pcm_out) == 0) {
    }
    music->au_next = 0;
    return StartSequence(music);
}

static int ADEC_Seek(void *context, double position);

static void ADEC_Delete(void *context)
{
    ADEC_Music *music = (ADEC_Music *)context;
    int i;

    if (music->opened) {
        while (music->queued > 0 && ReceiveFrame(music) >= 0) {
        }
        cellAdecEndSeq(music->handle);
        SDL_SemWaitTimeout(music->seq_done, ADEC_TIMEOUT);
        cellAdecClose(music->handle);
    }
    if (music->spurs) {
        SDL_PS3ReleaseSPURS();
    }
    if (music->module_loaded) {
        DoneWithModule(music->layer);
    }
    free(music->work);
    for (i = 0; i < ADEC_AHEAD; ++i) {
        free(music->au[i]);
    }
    free(music->pcm);
    if (music->pcm_out) {
        SDL_DestroySemaphore(music->pcm_out);
    }
    if (music->seq_done) {
        SDL_DestroySemaphore(music->seq_done);
    }
    SDL_free(music->index);
    if (music->stream) {
        SDL_FreeAudioStream(music->stream);
    }
    meta_tags_clear(&music->tags);
    if (music->freesrc) {
        SDL_RWclose(music->file.src);
    }
    SDL_free(music);
}

static void *ADEC_CreateFromRW(SDL_RWops *src, int freesrc)
{
    ADEC_Music *music;
    FrameInfo info;
    CellAdecType type;
    CellAdecAttr attr;
    CellAdecResourceEx res;
    CellAdecCb cb;
    Sint64 first;
    Uint32 h;
    int i;

    if (!SDL_GetHintBoolean(SDL_MIXER_HINT_PS3_SPU_DECODING, SDL_TRUE)) {
        Mix_SetError("music_ps3adec: SPU decoding is turned off");
        return NULL;
    }

    music = (ADEC_Music *)SDL_calloc(1, sizeof(ADEC_Music));
    if (!music) {
        SDL_OutOfMemory();
        return NULL;
    }
    music->volume = MIX_MAX_VOLUME;
    music->total = -1;
    meta_tags_init(&music->tags);

    if (MP3_RWinit(&music->file, src) < 0 ||
        mp3_read_tags(&music->tags, &music->file, SDL_FALSE) < 0) {
        meta_tags_clear(&music->tags);
        SDL_free(music);
        Mix_SetError("music_ps3adec: corrupt mp3 file (bad tags).");
        return NULL;
    }

    /* The first frame sets the stream's format */
    first = FindFirstFrame(music, &h);
    if (first < 0 || !ParseHeader(h, &info)) {
        meta_tags_clear(&music->tags);
        SDL_free(music);
        Mix_SetError("music_ps3adec: not an MPEG-1 Layer II or III stream");
        return NULL;
    }
    music->header = h;
    music->layer = info.layer;
    music->freq = info.freq;
    music->channels = info.channels;
    music->scan_pos = first;
    if (info.layer == 2) {
        music->sample_size = (int)sizeof(float);
    } else {
        music->sample_size = (int)sizeof(Sint16);
        music->skip_start = ADEC_DECODER_DELAY;
    }
    if (info.layer == 3 && info.length <= ADEC_MAX_FRAME) {
        Uint8 frame[ADEC_MAX_FRAME];
        if (MP3_RWseek(&music->file, first, RW_SEEK_SET) == first &&
            MP3_RWread(&music->file, frame, 1, (size_t)info.length) == (size_t)info.length &&
            ReadInfoFrame(music, frame, &info)) {
            music->scan_pos = first + info.length; /* the audio starts after it */
        }
    }

    for (i = 0; i < ADEC_AHEAD; ++i) {
        music->au[i] = (Uint8 *)memalign(128, ADEC_MAX_FRAME);
        if (!music->au[i]) {
            goto out_of_memory;
        }
    }
    music->pcm = (Uint8 *)memalign(128, ADEC_FRAME_SAMPLES * 2 * sizeof(float));
    music->pcm_out = SDL_CreateSemaphore(0);
    music->seq_done = SDL_CreateSemaphore(0);
    if (!music->pcm || !music->pcm_out || !music->seq_done) {
        goto out_of_memory;
    }

    if (UseModule(music->layer) < 0) {
        ADEC_Delete(music);
        return NULL;
    }
    music->module_loaded = SDL_TRUE;
    music->spurs = SDL_PS3AcquireSPURS();
    if (!music->spurs) {
        ADEC_Delete(music);
        return NULL;
    }
    type.audioCodecType = (music->layer == 2) ? CELL_ADEC_TYPE_MPEG_L2 : CELL_ADEC_TYPE_MP3;
    if (cellAdecQueryAttr(&type, &attr) != CELL_OK) {
        ADEC_Delete(music);
        Mix_SetError("music_ps3adec: cellAdecQueryAttr() failed");
        return NULL;
    }
    music->work = memalign(128, attr.workMemSize);
    if (!music->work) {
        goto out_of_memory;
    }
    SDL_zero(res);
    res.totalMemSize = attr.workMemSize;
    res.startAddr = music->work;
    res.ppuThreadPriority = ADEC_PPU_PRIORITY;
    res.ppuThreadStackSize = 16 * 1024;
    res.spurs = music->spurs;
    SDL_memset(res.priority, ADEC_SPURS_PRIORITY, sizeof(res.priority));
    res.maxContention = 1;
    cb.callbackFunc = ADEC_Callback;
    cb.callbackArg = music;
    if (cellAdecOpenEx(&type, &res, &cb, &music->handle) != CELL_OK) {
        ADEC_Delete(music);
        Mix_SetError("music_ps3adec: cellAdecOpenEx() failed");
        return NULL;
    }
    music->opened = SDL_TRUE;
    if (StartSequence(music) < 0) {
        ADEC_Delete(music);
        return NULL;
    }

    music->stream = SDL_NewAudioStream((music->layer == 2) ? AUDIO_F32SYS : AUDIO_S16SYS,
                                       (Uint8)music->channels, music->freq,
                                       music_spec.format, music_spec.channels, music_spec.freq);
    if (!music->stream) {
        goto out_of_memory;
    }
    music->discard = music->skip_start;
    music->freesrc = freesrc;
    return music;

out_of_memory:
    ADEC_Delete(music);
    SDL_OutOfMemory();
    return NULL;
}

static void ADEC_SetVolume(void *context, int volume)
{
    ADEC_Music *music = (ADEC_Music *)context;
    music->volume = volume;
}

static int ADEC_GetVolume(void *context)
{
    ADEC_Music *music = (ADEC_Music *)context;
    return music->volume;
}

static int ADEC_Play(void *context, int play_count)
{
    ADEC_Music *music = (ADEC_Music *)context;
    music->play_count = play_count;
    return ADEC_Seek(music, 0.0);
}

static void ADEC_Stop(void *context)
{
    ADEC_Music *music = (ADEC_Music *)context;
    SDL_AudioStreamClear(music->stream);
}

static int ADEC_GetSome(void *context, void *data, int bytes, SDL_bool *done)
{
    ADEC_Music *music = (ADEC_Music *)context;
    const SDL_bool ended = (music->total >= 0 && music->position >= music->total);
    int filled;

    filled = SDL_AudioStreamGet(music->stream, data, bytes);
    if (filled != 0) {
        return filled;
    }
    if (!music->play_count) {
        /* All done */
        *done = SDL_TRUE;
        return 0;
    }

    if (!ended) {
        if (SendFrames(music) < 0) {
            return -1;
        }
    }
    if (!ended && music->queued > 0) {
        const int frame_size = music->channels * music->sample_size;
        int samples = ReceiveFrame(music);
        const Uint8 *pcm = music->pcm;

        if (samples < 0) {
            return -1;
        }
        if (samples == 0) {
            /* A frame that couldn't be decoded, such as the first after a
               seek, whose bit reservoir is missing: it's silence, so that
               the frames after it keep their place */
            samples = ADEC_FRAME_SAMPLES;
            SDL_memset(music->pcm, 0, (size_t)samples * frame_size);
        }
        if (music->discard) {
            const int n = (Uint32)samples < music->discard ? samples : (int)music->discard;
            pcm += n * frame_size;
            samples -= n;
            music->discard -= (Uint32)n;
        }
        if (music->total >= 0 && music->position + samples > music->total) {
            samples = (int)(music->total - music->position);
        }
        if (samples > 0) {
            if (SDL_AudioStreamPut(music->stream, pcm, samples * frame_size) < 0) {
                return -1;
            }
            music->position += samples;
        }
        /* Keep the decoder busy while this is played */
        return SendFrames(music);
    }

    /* The end of the stream */
    if (music->play_count == 1) {
        music->play_count = 0;
        SDL_AudioStreamFlush(music->stream);
    } else {
        int play_count = -1;
        if (music->play_count > 0) {
            play_count = (music->play_count - 1);
        }
        if (ADEC_Play(music, play_count) < 0) {
            return -1;
        }
    }
    return 0;
}

static int ADEC_GetAudio(void *context, void *data, int bytes)
{
    ADEC_Music *music = (ADEC_Music *)context;
    return music_pcm_getaudio(context, data, bytes, music->volume, ADEC_GetSome);
}

static int ADEC_Seek(void *context, double position)
{
    ADEC_Music *music = (ADEC_Music *)context;
    Sint64 target = (Sint64)(position * music->freq);
    Sint64 sample;
    int frame, first;

    if (target < 0) {
        target = 0;
    }
    if (music->total >= 0 && target > music->total) {
        target = music->total;
    }
    /* The decoder needs the frames before the target for the bit reservoir */
    sample = target + music->skip_start;
    frame = (int)(sample / ADEC_FRAME_SAMPLES);
    first = frame > ADEC_PREROLL ? frame - ADEC_PREROLL : 0;

    if (ResetDecoder(music) < 0) {
        return -1;
    }
    music->next_frame = first;
    music->end_of_frames = SDL_FALSE;
    music->discard = (Uint32)(sample - (Sint64)first * ADEC_FRAME_SAMPLES);
    music->position = target;
    SDL_AudioStreamClear(music->stream);
    return 0;
}

static double ADEC_Tell(void *context)
{
    ADEC_Music *music = (ADEC_Music *)context;
    return (double)music->position / music->freq;
}

static double ADEC_Duration(void *context)
{
    ADEC_Music *music = (ADEC_Music *)context;

    if (music->total < 0) {
        /* Count the frames */
        IndexFrames(music, SDL_MAX_SINT32);
        music->total = (Sint64)music->index_count * ADEC_FRAME_SAMPLES - music->skip_start;
        if (music->total < 0) {
            music->total = 0;
        }
    }
    return (double)music->total / music->freq;
}

static const char *ADEC_GetMetaTag(void *context, Mix_MusicMetaTag tag_type)
{
    ADEC_Music *music = (ADEC_Music *)context;
    return meta_tags_get(&music->tags, tag_type);
}

Mix_MusicInterface Mix_MusicInterface_PS3ADEC =
{
    "PS3ADEC",
    MIX_MUSIC_PS3ADEC,
    MUS_MP3,
    SDL_FALSE,
    SDL_FALSE,

    NULL,   /* Load */
    NULL,   /* Open */
    ADEC_CreateFromRW,
    NULL,   /* CreateFromFile */
    ADEC_SetVolume,
    ADEC_GetVolume,
    ADEC_Play,
    NULL,   /* IsPlaying */
    ADEC_GetAudio,
    NULL,   /* Jump */
    ADEC_Seek,
    ADEC_Tell,
    ADEC_Duration,
    NULL,   /* LoopStart */
    NULL,   /* LoopEnd */
    NULL,   /* LoopLength */
    ADEC_GetMetaTag,
    NULL,   /* GetNumTracks */
    NULL,   /* StartTrack */
    NULL,   /* Pause */
    NULL,   /* Resume */
    ADEC_Stop,
    ADEC_Delete,
    NULL,   /* Close */
    ADEC_Unload  /* Unload: Mix_Quit() */
};

#endif /* MUSIC_MP3_PS3ADEC */

/* vi: set ts=4 sw=4 expandtab: */
