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

#ifdef MUSIC_OPUS_PS3OPUS

/* Ogg Opus playback on the PS3 with the SPU decoder in opus.sprx
   (PS3/prx/opus/ps3opus.c: libopus's decoder, built for the SPU), as
   music_ps3vorbis.c plays Ogg Vorbis: the decoder takes one packet at a
   time and decodes it on an SPU, in SDL's SPURS instance
   (SDL_PS3AcquireSPURS()), a few packets ahead of the audio being played.

   So the Ogg pages are read here, and the position of each packet's audio
   is worked out from their granule positions, as opusfile does: the
   pre-skip, start and end are trimmed the same way, and seeking starts
   80 ms before the target, as opusfile's does, for the decoder to settle.
   The header's output gain is applied, and loop tags and the other tags are
   those music_opus.c reads.

   Streams the SPU decoder doesn't take are left to music_opus.c: chained
   files (one stream after another), files whose first stream isn't Opus,
   and more than 2 channels. So is everything when the hint
   SDL_MIXER_PS3_SPU_DECODING is "0". */

#include "music_ps3opus.h"
#include "music_ps3adec.h" /* SDL_MIXER_HINT_PS3_SPU_DECODING */
#include "utils.h"

#include "SDL_hints.h"
#include "SDL_loadso.h"
#include "SDL_system.h"

#include <ogg/ogg.h>
#include <opusfile.h>
#include "ps3opus.h"

#define OPUS_MODULE      "opus.sprx"
#define OPUS_READ_SIZE   4096
#define OPUS_SEEK_LINEAR (64 * 1024) /* bytes read page by page when seeking, rather than halving */
#define OPUS_END_SCAN    (64 * 1024) /* bytes looked through at a time for the last page */
#define OPUS_PREROLL     (80 * 48)   /* samples decoded before a seek's target, as opusfile */

typedef struct
{
    void *handle;
    int loaded;
    int (*ogg_sync_init)(ogg_sync_state *);
    int (*ogg_sync_clear)(ogg_sync_state *);
    int (*ogg_sync_reset)(ogg_sync_state *);
    char *(*ogg_sync_buffer)(ogg_sync_state *, long);
    int (*ogg_sync_wrote)(ogg_sync_state *, long);
    long (*ogg_sync_pageseek)(ogg_sync_state *, ogg_page *);
    int (*ogg_stream_init)(ogg_stream_state *, int);
    int (*ogg_stream_clear)(ogg_stream_state *);
    int (*ogg_stream_reset_serialno)(ogg_stream_state *, int);
    int (*ogg_stream_pagein)(ogg_stream_state *, ogg_page *);
    int (*ogg_stream_packetout)(ogg_stream_state *, ogg_packet *);
    int (*ogg_page_serialno)(const ogg_page *);
    ogg_int64_t (*ogg_page_granulepos)(const ogg_page *);
    int (*ogg_page_bos)(const ogg_page *);
    int (*ogg_page_eos)(const ogg_page *);
    int (*opus_head_parse)(OpusHead *, const unsigned char *, size_t);
    int (*opus_tags_parse)(OpusTags *, const unsigned char *, size_t);
    void (*opus_tags_clear)(OpusTags *);
    int (*opus_packet_get_nb_samples)(const unsigned char *, opus_int32, opus_int32);
    PS3Opus_OpenFunc PS3Opus_Open;
    PS3Opus_DecodeFunc PS3Opus_Decode;
    PS3Opus_GetPcmFunc PS3Opus_GetPcm;
    PS3Opus_ResetFunc PS3Opus_Reset;
    PS3Opus_CloseFunc PS3Opus_Close;
} OPUS_Library;

static OPUS_Library lib;
static SDL_SpinLock lib_lock;

/* opus.sprx is loaded the first time music uses it, and kept until Mix_Quit()
   (or until the last music using it is freed after that), as SDL_mixer
   keeps the libraries it loads: a game that needed it once will most likely
   need it again, and loading a module takes a while */
static SDL_bool lib_kept;
static int UseLibrary(void)
{
    int result = 0;

    SDL_AtomicLock(&lib_lock);
    if (lib.loaded == 0) {
        lib.handle = SDL_LoadObject(OPUS_MODULE);
        if (!lib.handle) {
            result = -1;
        }
#define FUNCTION_LOADER(FUNC, SIG)                                \
        if (result == 0) {                                        \
            lib.FUNC = (SIG)SDL_LoadFunction(lib.handle, #FUNC);  \
            if (!lib.FUNC) {                                      \
                result = -1;                                      \
            }                                                     \
        }
        FUNCTION_LOADER(ogg_sync_init, int (*)(ogg_sync_state *))
        FUNCTION_LOADER(ogg_sync_clear, int (*)(ogg_sync_state *))
        FUNCTION_LOADER(ogg_sync_reset, int (*)(ogg_sync_state *))
        FUNCTION_LOADER(ogg_sync_buffer, char *(*)(ogg_sync_state *, long))
        FUNCTION_LOADER(ogg_sync_wrote, int (*)(ogg_sync_state *, long))
        FUNCTION_LOADER(ogg_sync_pageseek, long (*)(ogg_sync_state *, ogg_page *))
        FUNCTION_LOADER(ogg_stream_init, int (*)(ogg_stream_state *, int))
        FUNCTION_LOADER(ogg_stream_clear, int (*)(ogg_stream_state *))
        FUNCTION_LOADER(ogg_stream_reset_serialno, int (*)(ogg_stream_state *, int))
        FUNCTION_LOADER(ogg_stream_pagein, int (*)(ogg_stream_state *, ogg_page *))
        FUNCTION_LOADER(ogg_stream_packetout, int (*)(ogg_stream_state *, ogg_packet *))
        FUNCTION_LOADER(ogg_page_serialno, int (*)(const ogg_page *))
        FUNCTION_LOADER(ogg_page_granulepos, ogg_int64_t (*)(const ogg_page *))
        FUNCTION_LOADER(ogg_page_bos, int (*)(const ogg_page *))
        FUNCTION_LOADER(ogg_page_eos, int (*)(const ogg_page *))
        FUNCTION_LOADER(opus_head_parse, int (*)(OpusHead *, const unsigned char *, size_t))
        FUNCTION_LOADER(opus_tags_parse, int (*)(OpusTags *, const unsigned char *, size_t))
        FUNCTION_LOADER(opus_tags_clear, void (*)(OpusTags *))
        FUNCTION_LOADER(opus_packet_get_nb_samples, int (*)(const unsigned char *, opus_int32, opus_int32))
        FUNCTION_LOADER(PS3Opus_Open, PS3Opus_OpenFunc)
        FUNCTION_LOADER(PS3Opus_Decode, PS3Opus_DecodeFunc)
        FUNCTION_LOADER(PS3Opus_GetPcm, PS3Opus_GetPcmFunc)
        FUNCTION_LOADER(PS3Opus_Reset, PS3Opus_ResetFunc)
        FUNCTION_LOADER(PS3Opus_Close, PS3Opus_CloseFunc)
#undef FUNCTION_LOADER
        if (result < 0 && lib.handle) {
            SDL_UnloadObject(lib.handle);
            lib.handle = NULL;
        }
    }
    if (result == 0) {
        ++lib.loaded;
        if (!lib_kept) {
            lib_kept = SDL_TRUE;
            ++lib.loaded;
        }
    }
    SDL_AtomicUnlock(&lib_lock);
    return result;
}

static void DoneWithLibrary(void)
{
    SDL_AtomicLock(&lib_lock);
    if (lib.loaded > 0 && --lib.loaded == 0) {
        SDL_UnloadObject(lib.handle);
        lib.handle = NULL;
    }
    SDL_AtomicUnlock(&lib_lock);
}

/* Mix_Quit(): the module is unloaded now, or when the last music using it
   is freed */
static void OPUS_PS3_Unload(void)
{
    SDL_bool kept;

    SDL_AtomicLock(&lib_lock);
    kept = lib_kept;
    lib_kept = SDL_FALSE;
    SDL_AtomicUnlock(&lib_lock);
    if (kept) {
        DoneWithLibrary();
    }
}

/* A packet of the page being given to the decoder */
typedef struct
{
    size_t data;       /* where it is in packet_data */
    long bytes;
    int frames;        /* of audio it gives */
    Sint64 end;        /* where its audio ends, as a granule position */
    SDL_bool known;    /* whether end is known */
} OPUS_Packet;

/* A packet the decoder has */
typedef struct
{
    Sint64 end;
    SDL_bool known;
} OPUS_Queued;

typedef struct
{
    SDL_RWops *src;
    int freesrc;
    int play_count;
    int volume;
    Mix_MusicMetaTags tags;
    SDL_AudioStream *stream;
    SDL_bool library;

    /* The stream */
    int channels;
    int pre_skip;
    int gain;
    int serial;
    Sint64 data_start; /* where its first audio page is in the file */
    Sint64 file_end;
    Sint64 start;      /* the granule position of its first sample, after the pre-skip */
    Sint64 end;        /* and of the end */
    int loop;
    Sint64 loop_start;
    Sint64 loop_end;
    Sint64 loop_len;

    /* Reading it */
    ogg_sync_state sync;
    SDL_bool sync_init;
    ogg_stream_state os;
    SDL_bool os_init;
    Sint64 offset;     /* in the file, of the next byte that sync hasn't taken */
    Sint64 read_pos;   /* in the file, of the next byte to give it */
    OPUS_Packet *packets;
    int packet_count;
    int packet_size;
    int packet_next;
    Uint8 *packet_data;
    size_t packet_data_size;
    Sint64 anchor;       /* where the last packet's audio ends */
    SDL_bool anchored;
    SDL_bool at_start;   /* reading from the first audio page */
    SDL_bool end_of_input;

    /* The decoder */
    struct CellSpurs *spurs;
    OpusTags opus_tags;
    SDL_bool have_tags;
    PS3Opus_Decoder *decoder;
    OPUS_Queued queued[PS3OPUS_PACKETS];
    int queued_head;
    int queued_count;
    Sint64 discard_before; /* audio before this granule position isn't played */
    Sint64 position;       /* samples given out since the start */
} OPUS_Music;

static int SeekFile(OPUS_Music *music, Sint64 offset)
{
    if (SDL_RWseek(music->src, offset, RW_SEEK_SET) != offset) {
        return Mix_SetError("music_ps3opus: couldn't seek in the file");
    }
    lib.ogg_sync_reset(&music->sync);
    music->offset = offset;
    music->read_pos = offset;
    return 0;
}

/* The next page in the file: 1 if there's one, 0 at the end (or once past
   limit, if that's not negative), -1 on error */
static int ReadPage(OPUS_Music *music, ogg_page *page, Sint64 *page_offset, Sint64 limit)
{
    for (;;) {
        const long result = lib.ogg_sync_pageseek(&music->sync, page);
        char *buffer;
        size_t got;

        if (result > 0) {
            if (page_offset) {
                *page_offset = music->offset;
            }
            music->offset += result;
            return 1;
        }
        if (result < 0) {
            music->offset -= result; /* skipped bytes that weren't a page */
            continue;
        }
        if (limit >= 0 && music->read_pos >= limit) {
            return 0;
        }
        buffer = lib.ogg_sync_buffer(&music->sync, OPUS_READ_SIZE);
        if (!buffer) {
            return SDL_OutOfMemory();
        }
        got = SDL_RWread(music->src, buffer, 1, OPUS_READ_SIZE);
        if (got == 0) {
            return 0;
        }
        lib.ogg_sync_wrote(&music->sync, (long)got);
        music->read_pos += (Sint64)got;
    }
}

/* Reads the next page of the stream, and works out where the audio of the
   packets that end on it goes: as opusfile, the last one ends at the page's
   granule position, except on the last page, where it's the granule
   position that cuts the audio short (and on the first page if it's also
   the last, when there's less audio than the position says). Packets
   without audio (whose TOC is broken) are dropped, as opusfile does. 1 if
   there's a page, 0 at the end, -1 on error. */
static int ReadPackets(OPUS_Music *music)
{
    ogg_page page;
    ogg_packet op;
    Sint64 granule;
    SDL_bool eos, forward;
    Sint64 total = 0;
    size_t used = 0;
    int i, result;

    for (;;) {
        result = ReadPage(music, &page, NULL, -1);
        if (result <= 0) {
            return result;
        }
        if (lib.ogg_page_serialno(&page) != music->serial) {
            continue;
        }
        if (lib.ogg_page_bos(&page)) {
            return 0; /* another stream with the same number */
        }
        if (lib.ogg_stream_pagein(&music->os, &page) == 0) {
            break;
        }
    }
    granule = lib.ogg_page_granulepos(&page);
    eos = lib.ogg_page_eos(&page) ? SDL_TRUE : SDL_FALSE;

    music->packet_count = 0;
    music->packet_next = 0;
    while ((result = lib.ogg_stream_packetout(&music->os, &op)) != 0) {
        OPUS_Packet *p;
        int frames;

        if (result < 0) {
            continue; /* a gap in the stream; the granule positions put the rest right */
        }
        frames = (op.bytes > 0) ? lib.opus_packet_get_nb_samples(op.packet, (opus_int32)op.bytes, 48000) : -1;
        if (frames <= 0) {
            continue;
        }
        if (music->packet_count == music->packet_size) {
            const int size = music->packet_size ? music->packet_size * 2 : 64;
            OPUS_Packet *packets = (OPUS_Packet *)SDL_realloc(music->packets, size * sizeof(*packets));
            if (!packets) {
                return SDL_OutOfMemory();
            }
            music->packets = packets;
            music->packet_size = size;
        }
        if (used + (size_t)op.bytes > music->packet_data_size) {
            const size_t size = (used + (size_t)op.bytes) * 2;
            Uint8 *data = (Uint8 *)SDL_realloc(music->packet_data, size);
            if (!data) {
                return SDL_OutOfMemory();
            }
            music->packet_data = data;
            music->packet_data_size = size;
        }
        p = &music->packets[music->packet_count++];
        SDL_memcpy(music->packet_data + used, op.packet, (size_t)op.bytes);
        p->data = used;
        p->bytes = op.bytes;
        p->frames = frames;
        total += frames;
        used += (size_t)op.bytes;
    }
    if (music->packet_count == 0) {
        return 1;
    }

    forward = eos && (music->anchored || (music->at_start && granule - total < 0));
    if (granule != -1 && !forward) {
        Sint64 end = granule;
        for (i = music->packet_count - 1; i >= 0; --i) {
            music->packets[i].end = end;
            music->packets[i].known = SDL_TRUE;
            end -= music->packets[i].frames;
        }
    } else if (music->anchored || music->at_start) {
        /* The last page (which cuts the end), or one with no position */
        Sint64 end = music->anchored ? music->anchor : 0;
        for (i = 0; i < music->packet_count; ++i) {
            end += music->packets[i].frames;
            music->packets[i].end = end;
            music->packets[i].known = SDL_TRUE;
        }
    } else {
        for (i = 0; i < music->packet_count; ++i) {
            music->packets[i].known = SDL_FALSE;
        }
    }
    if (music->packets[music->packet_count - 1].known) {
        music->anchor = music->packets[music->packet_count - 1].end;
        music->anchored = SDL_TRUE;
    }
    music->at_start = SDL_FALSE;
    return 1;
}

/* Gives the decoder packets until it has as many as it takes */
static int SendPackets(OPUS_Music *music)
{
    while (!music->end_of_input) {
        OPUS_Packet *p;
        int result;

        if (music->packet_next == music->packet_count) {
            result = ReadPackets(music);
            if (result < 0) {
                return -1;
            }
            if (result == 0) {
                music->end_of_input = SDL_TRUE;
            }
            continue;
        }

        p = &music->packets[music->packet_next];
        result = lib.PS3Opus_Decode(music->decoder, music->packet_data + p->data, (int)p->bytes);
        if (result == PS3OPUS_FULL) {
            break;
        }
        if (result < 0) {
            return Mix_SetError("music_ps3opus: the decoder failed (%d)", result);
        }
        {
            OPUS_Queued *q = &music->queued[(music->queued_head + music->queued_count) % PS3OPUS_PACKETS];
            q->end = p->end;
            q->known = p->known;
            ++music->queued_count;
        }
        ++music->packet_next;
    }
    return 0;
}

/* Whether a packet ends on the page that didn't start on it (and so isn't
   there when reading starts with the page) */
static SDL_bool HasWholePacket(const ogg_page *page)
{
    const int segments = page->header[26];
    SDL_bool continued = (page->header[5] & 1) ? SDL_TRUE : SDL_FALSE;
    int i;

    for (i = 0; i < segments; ++i) {
        if (page->header[27 + i] < 255) {
            if (!continued) {
                return SDL_TRUE;
            }
            continued = SDL_FALSE;
        }
    }
    return SDL_FALSE;
}

/* Where to start reading to play from the granule position target (which
   already has the pre-roll taken off): the last page before the audio of
   the target. If no packet on it is whole, the page before it. */
static Sint64 FindSeekPage(OPUS_Music *music, Sint64 target)
{
    ogg_page page;
    Sint64 lo = music->data_start;
    Sint64 hi = music->file_end;
    Sint64 offset, prev = -1, cur = -1;
    SDL_bool cur_whole = SDL_FALSE;

    while (hi - lo > OPUS_SEEK_LINEAR) {
        const Sint64 mid = lo + (hi - lo) / 2;
        SDL_bool found = SDL_FALSE;
        Sint64 granule = 0;

        if (SeekFile(music, mid) < 0) {
            return -1;
        }
        while (ReadPage(music, &page, &offset, hi) == 1 && offset < hi) {
            if (lib.ogg_page_serialno(&page) == music->serial && lib.ogg_page_granulepos(&page) != -1) {
                found = SDL_TRUE;
                granule = lib.ogg_page_granulepos(&page);
                break;
            }
        }
        if (found && granule <= target) {
            lo = offset;
        } else {
            hi = mid;
        }
    }

    /* The last pages before it, looking from a little before lo */
    offset = lo - OPUS_SEEK_LINEAR;
    if (offset < music->data_start) {
        offset = music->data_start;
    }
    if (SeekFile(music, offset) < 0) {
        return -1;
    }
    while (ReadPage(music, &page, &offset, -1) == 1) {
        Sint64 granule;
        if (lib.ogg_page_serialno(&page) != music->serial) {
            continue;
        }
        granule = lib.ogg_page_granulepos(&page);
        if (granule == -1) {
            continue;
        }
        if (granule > target) {
            break;
        }
        prev = cur;
        cur = offset;
        cur_whole = HasWholePacket(&page);
    }
    if (cur >= 0 && cur_whole) {
        return cur;
    }
    return (prev >= 0) ? prev : music->data_start;
}

/* Plays from the sample at position (counted from the start); the audio
   already given out is dropped, unless it's a jump back to the loop start */
static int SeekSample(OPUS_Music *music, Sint64 position, SDL_bool clear)
{
    Sint64 target, from, page_target;

    if (position < 0) {
        position = 0;
    }
    if (position > music->end - music->start) {
        position = music->end - music->start;
    }
    target = music->start + position;

    if (lib.PS3Opus_Reset(music->decoder) < 0) {
        return Mix_SetError("music_ps3opus: the decoder stopped");
    }
    music->queued_head = 0;
    music->queued_count = 0;
    music->packet_count = 0;
    music->packet_next = 0;
    music->anchored = SDL_FALSE;
    music->end_of_input = SDL_FALSE;
    lib.ogg_stream_reset_serialno(&music->os, music->serial);

    /* From the start, or from a little before the target, as opusfile */
    page_target = target - OPUS_PREROLL;
    from = (position > 0 && page_target > music->start - music->pre_skip) ?
           FindSeekPage(music, page_target) : music->data_start;
    if (from < 0 || SeekFile(music, from) < 0) {
        return -1;
    }
    music->at_start = (from == music->data_start);
    music->discard_before = target;
    music->position = position;
    if (clear) {
        SDL_AudioStreamClear(music->stream);
    }
    return 0;
}

static void OPUS_PS3_Delete(void *context)
{
    OPUS_Music *music = (OPUS_Music *)context;

    if (music->have_tags) {
        lib.opus_tags_clear(&music->opus_tags);
    }
    if (music->decoder) {
        lib.PS3Opus_Close(music->decoder);
    }
    if (music->spurs) {
        SDL_PS3ReleaseSPURS();
    }
    if (music->os_init) {
        lib.ogg_stream_clear(&music->os);
    }
    if (music->sync_init) {
        lib.ogg_sync_clear(&music->sync);
    }
    if (music->library) {
        DoneWithLibrary();
    }
    SDL_free(music->packets);
    SDL_free(music->packet_data);
    if (music->stream) {
        SDL_FreeAudioStream(music->stream);
    }
    meta_tags_clear(&music->tags);
    if (music->freesrc) {
        SDL_RWclose(music->src);
    }
    SDL_free(music);
}

/* Reads the headers of the first stream, which must be Opus, with no more
   than 2 channels in one Opus stream */
static int ReadHeaders(OPUS_Music *music)
{
    ogg_page page;
    ogg_packet op;
    OpusHead head;
    int count = 0, result = -1, i;

    while (count < 2) {
        if (ReadPage(music, &page, NULL, -1) != 1) {
            break;
        }
        if (count == 0) {
            /* The first packet of the first stream */
            if (!lib.ogg_page_bos(&page)) {
                break;
            }
            music->serial = lib.ogg_page_serialno(&page);
            lib.ogg_stream_reset_serialno(&music->os, music->serial);
        }
        if (lib.ogg_page_serialno(&page) != music->serial || lib.ogg_stream_pagein(&music->os, &page) < 0) {
            continue;
        }
        result = 0;
        while (count < 2 && (result = lib.ogg_stream_packetout(&music->os, &op)) != 0) {
            if (result < 0) {
                break;
            }
            if (count == 0) {
                if (lib.opus_head_parse(&head, op.packet, (size_t)op.bytes) < 0) {
                    return Mix_SetError("music_ps3opus: not an Ogg Opus stream");
                }
            } else {
                if (lib.opus_tags_parse(&music->opus_tags, op.packet, (size_t)op.bytes) < 0) {
                    result = -1;
                    break;
                }
                music->have_tags = SDL_TRUE;
            }
            ++count;
        }
        if (result < 0) {
            break;
        }
        if (count == 2) {
            /* The audio starts on the next page */
            if (lib.ogg_stream_packetout(&music->os, &op) != 0) {
                count = 0;
            }
            break;
        }
    }
    if (count != 2) {
        return Mix_SetError("music_ps3opus: not an Ogg Opus stream");
    }

    /* One stream of 1 or 2 channels, in their own order */
    if (head.channel_count < 1 || head.channel_count > PS3OPUS_MAX_CHANNELS ||
        head.stream_count != 1 || head.coupled_count != head.channel_count - 1) {
        return Mix_SetError("music_ps3opus: the SPU decoder doesn't take this stream");
    }
    for (i = 0; i < head.channel_count; ++i) {
        if (head.mapping[i] != i) {
            return Mix_SetError("music_ps3opus: the SPU decoder doesn't take this stream");
        }
    }
    music->channels = head.channel_count;
    music->pre_skip = (int)head.pre_skip;
    music->gain = head.output_gain;
    music->data_start = music->offset;
    return 0;
}

/* Starts the decoder */
static int OpenDecoder(OPUS_Music *music)
{
    int error = 0;

    music->decoder = lib.PS3Opus_Open(music->spurs, music->channels, music->gain, &error);
    if (!music->decoder) {
        if (error == PS3OPUS_ERROR_UNSUPPORTED) {
            return Mix_SetError("music_ps3opus: the SPU decoder doesn't take this stream");
        }
        return Mix_SetError("music_ps3opus: couldn't start the decoder (%d)", error);
    }
    return 0;
}

/* Where the stream starts: as opusfile, from the first audio page's
   granule position, less the audio of the packets on it, and then the
   pre-skip */
static int FindStart(OPUS_Music *music)
{
    int result;

    if (SeekFile(music, music->data_start) < 0) {
        return -1;
    }
    music->at_start = SDL_TRUE;
    music->anchored = SDL_FALSE;
    music->packet_count = 0;
    do {
        result = ReadPackets(music);
    } while (result == 1 && music->packet_count == 0);
    if (result != 1 || !music->packets[0].known) {
        return Mix_SetError("music_ps3opus: no audio in the stream");
    }
    music->start = music->packets[0].end - music->packets[0].frames;
    if (music->start < 0) {
        return Mix_SetError("music_ps3opus: the stream's first position is wrong");
    }
    music->start += music->pre_skip;
    lib.ogg_stream_reset_serialno(&music->os, music->serial);
    return 0;
}

/* The end of the stream: the granule position of its last page. Files with
   more than one stream one after another are left to music_ogg.c. */
static int FindEnd(OPUS_Music *music)
{
    ogg_page page;
    Sint64 pos = music->file_end;
    Sint64 offset;
    SDL_bool last = SDL_TRUE;

    while (pos > music->data_start) {
        Sint64 from = pos - OPUS_END_SCAN;
        SDL_bool found = SDL_FALSE;
        int last_serial = music->serial;

        if (from < music->data_start) {
            from = music->data_start;
        }
        if (SeekFile(music, from) < 0) {
            return -1;
        }
        while (ReadPage(music, &page, &offset, pos) == 1 && offset < pos) {
            const int serial = lib.ogg_page_serialno(&page);
            if (serial == music->serial && lib.ogg_page_granulepos(&page) != -1) {
                music->end = lib.ogg_page_granulepos(&page);
                found = SDL_TRUE;
            }
            if (lib.ogg_page_bos(&page) && serial != music->serial) {
                return Mix_SetError("music_ps3opus: more than one stream");
            }
            last_serial = serial;
        }
        if (last && last_serial != music->serial) {
            return Mix_SetError("music_ps3opus: more than one stream");
        }
        last = SDL_FALSE;
        if (found) {
            return 0;
        }
        pos = from;
    }
    return Mix_SetError("music_ps3opus: no audio in the stream");
}

/* Loop tags and other tags, as music_opus.c reads them */
static void ReadComments(OPUS_Music *music)
{
    const OpusTags *tags = &music->opus_tags;
    SDL_bool is_loop_length = SDL_FALSE;
    int i;

    for (i = 0; i < tags->comments; i++) {
        char *param = SDL_strdup(tags->user_comments[i]);
        char *argument = param;
        char *value;

        if (!param) {
            break;
        }
        value = SDL_strchr(param, '=');
        if (value == NULL) {
            value = param + SDL_strlen(param);
        } else {
            *(value++) = '\0';
        }

        /* Want to match LOOP-START, LOOP_START, etc. Remove - or _ from
         * string if it is present at position 4. */
        if (_Mix_IsLoopTag(argument) && ((argument[4] == '_') || (argument[4] == '-'))) {
            SDL_memmove(argument + 4, argument + 5, SDL_strlen(argument) - 4);
        }

        if (SDL_strcasecmp(argument, "LOOPSTART") == 0)
            music->loop_start = _Mix_ParseTime(value, 48000);
        else if (SDL_strcasecmp(argument, "LOOPLENGTH") == 0) {
            music->loop_len = SDL_strtoll(value, NULL, 10);
            is_loop_length = SDL_TRUE;
        } else if (SDL_strcasecmp(argument, "LOOPEND") == 0) {
            music->loop_end = _Mix_ParseTime(value, 48000);
            is_loop_length = SDL_FALSE;
        } else if (SDL_strcasecmp(argument, "TITLE") == 0) {
            meta_tags_set(&music->tags, MIX_META_TITLE, value);
        } else if (SDL_strcasecmp(argument, "ARTIST") == 0) {
            meta_tags_set(&music->tags, MIX_META_ARTIST, value);
        } else if (SDL_strcasecmp(argument, "ALBUM") == 0) {
            meta_tags_set(&music->tags, MIX_META_ALBUM, value);
        } else if (SDL_strcasecmp(argument, "COPYRIGHT") == 0) {
            meta_tags_set(&music->tags, MIX_META_COPYRIGHT, value);
        }
        SDL_free(param);
    }

    if (is_loop_length) {
        music->loop_end = music->loop_start + music->loop_len;
    } else {
        music->loop_len = music->loop_end - music->loop_start;
    }

    /* Ignore invalid loop tag */
    if (music->loop_start < 0 || music->loop_len < 0 || music->loop_end < 0) {
        music->loop_start = 0;
        music->loop_len = 0;
        music->loop_end = 0;
    }
    if ((music->loop_end > 0) && (music->loop_end <= music->end - music->start) &&
        (music->loop_start < music->loop_end)) {
        music->loop = 1;
    }
}

static void *OPUS_PS3_CreateFromRW(SDL_RWops *src, int freesrc)
{
    OPUS_Music *music;
    Sint64 base, size;

    if (!SDL_GetHintBoolean(SDL_MIXER_HINT_PS3_SPU_DECODING, SDL_TRUE)) {
        Mix_SetError("music_ps3opus: SPU decoding is turned off");
        return NULL;
    }
    base = SDL_RWtell(src);
    size = SDL_RWsize(src);
    if (base < 0 || size <= base) {
        Mix_SetError("music_ps3opus: the stream can't seek");
        return NULL;
    }

    music = (OPUS_Music *)SDL_calloc(1, sizeof(OPUS_Music));
    if (!music) {
        SDL_OutOfMemory();
        return NULL;
    }
    music->src = src;
    music->volume = MIX_MAX_VOLUME;
    music->file_end = size;
    meta_tags_init(&music->tags);

    if (UseLibrary() < 0) {
        OPUS_PS3_Delete(music);
        return NULL;
    }
    music->library = SDL_TRUE;
    lib.ogg_sync_init(&music->sync);
    music->sync_init = SDL_TRUE;
    lib.ogg_stream_init(&music->os, 0);
    music->os_init = SDL_TRUE;
    music->spurs = SDL_PS3AcquireSPURS();
    if (!music->spurs) {
        OPUS_PS3_Delete(music);
        return NULL;
    }

    if (SeekFile(music, base) < 0 ||
        ReadHeaders(music) < 0 ||
        FindEnd(music) < 0 ||
        OpenDecoder(music) < 0 ||
        FindStart(music) < 0) {
        OPUS_PS3_Delete(music);
        return NULL;
    }
    if (music->end < music->start) {
        music->end = music->start;
    }
    ReadComments(music);

    music->stream = SDL_NewAudioStream(AUDIO_F32SYS, (Uint8)music->channels, 48000,
                                       music_spec.format, music_spec.channels, music_spec.freq);
    if (!music->stream) {
        OPUS_PS3_Delete(music);
        return NULL;
    }
    if (SeekSample(music, 0, SDL_TRUE) < 0) {
        OPUS_PS3_Delete(music);
        return NULL;
    }
    music->freesrc = freesrc;
    return music;
}

static void OPUS_PS3_SetVolume(void *context, int volume)
{
    OPUS_Music *music = (OPUS_Music *)context;
    music->volume = volume;
}

static int OPUS_PS3_GetVolume(void *context)
{
    OPUS_Music *music = (OPUS_Music *)context;
    return music->volume;
}

static int OPUS_PS3_Play(void *context, int play_count)
{
    OPUS_Music *music = (OPUS_Music *)context;
    music->play_count = play_count;
    return SeekSample(music, 0, SDL_TRUE);
}

static void OPUS_PS3_Stop(void *context)
{
    OPUS_Music *music = (OPUS_Music *)context;
    SDL_AudioStreamClear(music->stream);
}

/* Takes the audio of the oldest packet the decoder has, and plays what of
   it comes after any seek's target and before the end (or the loop's end,
   when it then seeks back to the loop's start) */
static int TakePacket(OPUS_Music *music)
{
    const OPUS_Queued q = music->queued[music->queued_head];
    const float *pcm;
    const int frames = lib.PS3Opus_GetPcm(music->decoder, &pcm);
    SDL_bool looped = SDL_FALSE;

    if (frames < 0) {
        return Mix_SetError("music_ps3opus: the decoder failed (%d)", frames);
    }
    music->queued_head = (music->queued_head + 1) % PS3OPUS_PACKETS;
    --music->queued_count;

    if (q.known && frames > 0) {
        const Sint64 first = q.end - frames;
        Sint64 from = first, to = q.end;

        if (from < music->discard_before) {
            from = music->discard_before;
        }
        if (to > music->end) {
            to = music->end;
        }
        if (music->loop && music->play_count != 1 && to - music->start >= music->loop_end) {
            to = music->start + music->loop_end;
            looped = SDL_TRUE;
        }
        if (to > from) {
            const float *samples = pcm + (from - first) * music->channels;
            const int count = (int)(to - from) * music->channels;

            if (SDL_AudioStreamPut(music->stream, samples, count * (int)sizeof(float)) < 0) {
                return -1;
            }
            music->position = to - music->start;
        }
    }
    if (looped) {
        if (music->play_count > 0) {
            --music->play_count;
        }
        return SeekSample(music, music->loop_start, SDL_FALSE);
    }
    return 0;
}

static int OPUS_PS3_GetSome(void *context, void *data, int bytes, SDL_bool *done)
{
    OPUS_Music *music = (OPUS_Music *)context;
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

    /* Packets before a seek's target give nothing, and SDL_mixer stops
       music that gives nothing too many times, so they're skipped here */
    while (music->start + music->position < music->end) {
        if (SendPackets(music) < 0) {
            return -1;
        }
        if (music->queued_count == 0) {
            break;
        }
        if (TakePacket(music) < 0) {
            return -1;
        }
        if (SDL_AudioStreamAvailable(music->stream) > 0) {
            /* Keep the decoder busy while this is played */
            return SendPackets(music);
        }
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
        if (OPUS_PS3_Play(music, play_count) < 0) {
            return -1;
        }
    }
    return 0;
}

static int OPUS_PS3_GetAudio(void *context, void *data, int bytes)
{
    OPUS_Music *music = (OPUS_Music *)context;
    return music_pcm_getaudio(context, data, bytes, music->volume, OPUS_PS3_GetSome);
}

static int OPUS_PS3_Seek(void *context, double position)
{
    OPUS_Music *music = (OPUS_Music *)context;
    return SeekSample(music, (Sint64)(position * 48000), SDL_TRUE);
}

static double OPUS_PS3_Tell(void *context)
{
    OPUS_Music *music = (OPUS_Music *)context;
    return (double)music->position / 48000.0;
}

static double OPUS_PS3_Duration(void *context)
{
    OPUS_Music *music = (OPUS_Music *)context;
    return (double)(music->end - music->start) / 48000.0;
}

static double OPUS_PS3_LoopStart(void *context)
{
    OPUS_Music *music = (OPUS_Music *)context;
    if (music->loop > 0) {
        return (double)music->loop_start / 48000.0;
    }
    return -1.0;
}

static double OPUS_PS3_LoopEnd(void *context)
{
    OPUS_Music *music = (OPUS_Music *)context;
    if (music->loop > 0) {
        return (double)music->loop_end / 48000.0;
    }
    return -1.0;
}

static double OPUS_PS3_LoopLength(void *context)
{
    OPUS_Music *music = (OPUS_Music *)context;
    if (music->loop > 0) {
        return (double)music->loop_len / 48000.0;
    }
    return -1.0;
}

static const char *OPUS_PS3_GetMetaTag(void *context, Mix_MusicMetaTag tag_type)
{
    OPUS_Music *music = (OPUS_Music *)context;
    return meta_tags_get(&music->tags, tag_type);
}

Mix_MusicInterface Mix_MusicInterface_PS3OPUS =
{
    "PS3OPUS",
    MIX_MUSIC_PS3OPUS,
    MUS_OPUS,
    SDL_FALSE,
    SDL_FALSE,

    NULL,   /* Load */
    NULL,   /* Open */
    OPUS_PS3_CreateFromRW,
    NULL,   /* CreateFromFile */
    OPUS_PS3_SetVolume,
    OPUS_PS3_GetVolume,
    OPUS_PS3_Play,
    NULL,   /* IsPlaying */
    OPUS_PS3_GetAudio,
    NULL,   /* Jump */
    OPUS_PS3_Seek,
    OPUS_PS3_Tell,
    OPUS_PS3_Duration,
    OPUS_PS3_LoopStart,
    OPUS_PS3_LoopEnd,
    OPUS_PS3_LoopLength,
    OPUS_PS3_GetMetaTag,
    NULL,   /* GetNumTracks */
    NULL,   /* StartTrack */
    NULL,   /* Pause */
    NULL,   /* Resume */
    OPUS_PS3_Stop,
    OPUS_PS3_Delete,
    NULL,   /* Close */
    OPUS_PS3_Unload  /* Unload: Mix_Quit() */
};

#endif /* MUSIC_OPUS_PS3OPUS */

/* vi: set ts=4 sw=4 expandtab: */
