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

#ifdef MUSIC_OGG_PS3VORBIS

/* Ogg Vorbis playback on the PS3 with the SPU decoder in vorbis.sprx
   (PS3/prx/vorbis/ps3vorbis.c), the way music_ps3adec.c plays MP3 with the
   firmware's decoder: the decoder takes one packet at a time and decodes
   it on an SPU, in SDL's SPURS instance (SDL_PS3AcquireSPURS()), a few
   packets ahead of the audio being played.

   So the Ogg pages are read here, and the position of each packet's audio
   is worked out from their granule positions, as vorbisfile does: the
   start and end are trimmed the same way, and seeking looks for the pages
   around the target in the file. Loop tags and the other tags are those
   music_ogg.c reads.

   Streams the SPU decoder doesn't take are left to music_ogg.c: chained
   files (one stream after another), files whose first stream isn't Vorbis,
   floor 0 (which no encoder has made since 2001), and streams that need
   more of the SPU's local store than there is, such as 8 channels. So is
   everything when the hint SDL_MIXER_PS3_SPU_DECODING is "0". */

#include "music_ps3vorbis.h"
#include "music_ps3adec.h" /* SDL_MIXER_HINT_PS3_SPU_DECODING */
#include "remap_channels.h"
#include "utils.h"

#include "SDL_hints.h"
#include "SDL_loadso.h"
#include "SDL_system.h"

#include <ogg/ogg.h>
#include <vorbis/codec.h>
#include "ps3vorbis.h"

#define VORBIS_MODULE      "vorbis.sprx"
#define VORBIS_READ_SIZE   4096
#define VORBIS_SEEK_LINEAR (64 * 1024) /* bytes read page by page when seeking, rather than halving */
#define VORBIS_END_SCAN    (64 * 1024) /* bytes looked through at a time for the last page */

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
    int (*vorbis_synthesis_idheader)(ogg_packet *);
    PS3Vorbis_OpenFunc PS3Vorbis_Open;
    PS3Vorbis_CommentFunc PS3Vorbis_Comment;
    PS3Vorbis_InfoFunc PS3Vorbis_Info;
    PS3Vorbis_PacketBlocksizeFunc PS3Vorbis_PacketBlocksize;
    PS3Vorbis_DecodeFunc PS3Vorbis_Decode;
    PS3Vorbis_GetPcmFunc PS3Vorbis_GetPcm;
    PS3Vorbis_ResetFunc PS3Vorbis_Reset;
    PS3Vorbis_CloseFunc PS3Vorbis_Close;
} VORBIS_Library;

static VORBIS_Library lib;
static SDL_SpinLock lib_lock;

/* vorbis.sprx is loaded the first time music uses it, and kept until Mix_Quit()
   (or until the last music using it is freed after that), as SDL_mixer
   keeps the libraries it loads: a game that needed it once will most likely
   need it again, and loading a module takes a while */
static SDL_bool lib_kept;
static int UseLibrary(void)
{
    int result = 0;

    SDL_AtomicLock(&lib_lock);
    if (lib.loaded == 0) {
        lib.handle = SDL_LoadObject(VORBIS_MODULE);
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
        FUNCTION_LOADER(vorbis_synthesis_idheader, int (*)(ogg_packet *))
        FUNCTION_LOADER(PS3Vorbis_Open, PS3Vorbis_OpenFunc)
        FUNCTION_LOADER(PS3Vorbis_Comment, PS3Vorbis_CommentFunc)
        FUNCTION_LOADER(PS3Vorbis_Info, PS3Vorbis_InfoFunc)
        FUNCTION_LOADER(PS3Vorbis_PacketBlocksize, PS3Vorbis_PacketBlocksizeFunc)
        FUNCTION_LOADER(PS3Vorbis_Decode, PS3Vorbis_DecodeFunc)
        FUNCTION_LOADER(PS3Vorbis_GetPcm, PS3Vorbis_GetPcmFunc)
        FUNCTION_LOADER(PS3Vorbis_Reset, PS3Vorbis_ResetFunc)
        FUNCTION_LOADER(PS3Vorbis_Close, PS3Vorbis_CloseFunc)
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
static void VORBIS_PS3_Unload(void)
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
} VORBIS_Packet;

/* A packet the decoder has */
typedef struct
{
    Sint64 end;
    SDL_bool known;
} VORBIS_Queued;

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
    long rate;
    int serial;
    Sint64 data_start; /* where its first audio page is in the file */
    Sint64 file_end;
    Sint64 start;      /* the granule position of its first sample */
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
    VORBIS_Packet *packets;
    int packet_count;
    int packet_size;
    int packet_next;
    Uint8 *packet_data;
    size_t packet_data_size;
    long prev_blocksize; /* of the last audio packet, 0 after a reset */
    Sint64 anchor;       /* where the last packet's audio ends */
    SDL_bool anchored;
    SDL_bool at_start;   /* reading from the first audio page */
    SDL_bool end_of_input;

    /* The decoder */
    struct CellSpurs *spurs;
    ogg_packet headers[3]; /* until the decoder has them */
    PS3Vorbis_Decoder *decoder;
    VORBIS_Queued queued[PS3VORBIS_RING];
    int queued_head;
    int queued_count;
    Sint64 discard_before; /* audio before this granule position isn't played */
    Sint64 position;       /* samples given out since the start */
} VORBIS_Music;

static int SeekFile(VORBIS_Music *music, Sint64 offset)
{
    if (SDL_RWseek(music->src, offset, RW_SEEK_SET) != offset) {
        return Mix_SetError("music_ps3vorbis: couldn't seek in the file");
    }
    lib.ogg_sync_reset(&music->sync);
    music->offset = offset;
    music->read_pos = offset;
    return 0;
}

/* The next page in the file: 1 if there's one, 0 at the end (or once past
   limit, if that's not negative), -1 on error */
static int ReadPage(VORBIS_Music *music, ogg_page *page, Sint64 *page_offset, Sint64 limit)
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
        buffer = lib.ogg_sync_buffer(&music->sync, VORBIS_READ_SIZE);
        if (!buffer) {
            return SDL_OutOfMemory();
        }
        got = SDL_RWread(music->src, buffer, 1, VORBIS_READ_SIZE);
        if (got == 0) {
            return 0;
        }
        lib.ogg_sync_wrote(&music->sync, (long)got);
        music->read_pos += (Sint64)got;
    }
}

/* Reads the next page of the stream, and works out where the audio of the
   packets that end on it goes: as vorbisfile, the last one ends at the
   page's granule position, except on the last page, where it's the
   granule position that cuts the audio short. 1 if there's a page, 0 at
   the end, -1 on error. */
static int ReadPackets(VORBIS_Music *music)
{
    ogg_page page;
    ogg_packet op;
    Sint64 granule;
    SDL_bool eos;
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
        VORBIS_Packet *p;
        long blocksize;

        if (result < 0) {
            continue; /* a gap in the stream; the granule positions put the rest right */
        }
        if (music->packet_count == music->packet_size) {
            const int size = music->packet_size ? music->packet_size * 2 : 64;
            VORBIS_Packet *packets = (VORBIS_Packet *)SDL_realloc(music->packets, size * sizeof(*packets));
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
        p->frames = 0;
        used += (size_t)op.bytes;

        /* As the decoder counts it */
        blocksize = lib.PS3Vorbis_PacketBlocksize(music->decoder, &op);
        if (blocksize > 0) {
            if (music->prev_blocksize > 0) {
                p->frames = (int)(music->prev_blocksize / 4 + blocksize / 4);
            }
            music->prev_blocksize = blocksize;
        }
    }
    if (music->packet_count == 0) {
        return 1;
    }

    if (granule != -1 && !(eos && (music->anchored || music->at_start))) {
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
static int SendPackets(VORBIS_Music *music)
{
    while (!music->end_of_input) {
        VORBIS_Packet *p;
        ogg_packet op;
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
        SDL_zero(op);
        op.packet = music->packet_data + p->data;
        op.bytes = p->bytes;
        result = lib.PS3Vorbis_Decode(music->decoder, &op);
        if (result == PS3VORBIS_FULL) {
            break;
        }
        if (result < 0) {
            return Mix_SetError("music_ps3vorbis: the decoder failed (%d)", result);
        }
        if (result == PS3VORBIS_QUEUED) {
            VORBIS_Queued *q = &music->queued[(music->queued_head + music->queued_count) % PS3VORBIS_RING];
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

/* Where to start reading to play from the granule position target: the
   last page before the audio of the target, whose last packet comes before
   the target's, to overlap with. If no packet on it is whole, the page
   before it. */
static Sint64 FindSeekPage(VORBIS_Music *music, Sint64 target)
{
    ogg_page page;
    Sint64 lo = music->data_start;
    Sint64 hi = music->file_end;
    Sint64 offset, prev = -1, cur = -1;
    SDL_bool cur_whole = SDL_FALSE;

    while (hi - lo > VORBIS_SEEK_LINEAR) {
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
    offset = lo - VORBIS_SEEK_LINEAR;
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
static int SeekSample(VORBIS_Music *music, Sint64 position, SDL_bool clear)
{
    Sint64 target, from;

    if (position < 0) {
        position = 0;
    }
    if (position > music->end - music->start) {
        position = music->end - music->start;
    }
    target = music->start + position;

    if (lib.PS3Vorbis_Reset(music->decoder) < 0) {
        return Mix_SetError("music_ps3vorbis: the decoder stopped");
    }
    music->queued_head = 0;
    music->queued_count = 0;
    music->packet_count = 0;
    music->packet_next = 0;
    music->prev_blocksize = 0;
    music->anchored = SDL_FALSE;
    music->end_of_input = SDL_FALSE;
    lib.ogg_stream_reset_serialno(&music->os, music->serial);

    from = (position > 0) ? FindSeekPage(music, target) : music->data_start;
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

static void FreeHeaders(VORBIS_Music *music)
{
    int i;

    for (i = 0; i < 3; ++i) {
        SDL_free(music->headers[i].packet);
        music->headers[i].packet = NULL;
    }
}

static void VORBIS_Delete(void *context)
{
    VORBIS_Music *music = (VORBIS_Music *)context;

    FreeHeaders(music);
    if (music->decoder) {
        lib.PS3Vorbis_Close(music->decoder);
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

/* Reads the headers of the first stream, which must be Vorbis */
static int ReadHeaders(VORBIS_Music *music)
{
    ogg_page page;
    ogg_packet op;
    ogg_packet *headers = music->headers;
    int count = 0, result = -1;

    while (count < 3) {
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
        while (count < 3 && (result = lib.ogg_stream_packetout(&music->os, &op)) != 0) {
            if (result < 0) {
                break;
            }
            headers[count] = op;
            headers[count].packet = (unsigned char *)SDL_malloc(op.bytes ? (size_t)op.bytes : 1);
            if (!headers[count].packet) {
                result = SDL_OutOfMemory();
                break;
            }
            SDL_memcpy(headers[count].packet, op.packet, (size_t)op.bytes);
            ++count;
            if (count == 1 && !lib.vorbis_synthesis_idheader(&headers[0])) {
                result = -1;
                break;
            }
        }
        if (result < 0) {
            break;
        }
        if (count == 3) {
            /* The audio starts on the next page */
            if (lib.ogg_stream_packetout(&music->os, &op) != 0) {
                count = 0;
            }
            break;
        }
    }
    if (count != 3) {
        return Mix_SetError("music_ps3vorbis: not an Ogg Vorbis stream");
    }
    music->data_start = music->offset;
    return 0;
}

/* Opens the decoder with the headers */
static int OpenDecoder(VORBIS_Music *music)
{
    ogg_packet *header_list[3];
    int error = 0, i;

    for (i = 0; i < 3; ++i) {
        header_list[i] = &music->headers[i];
    }
    music->decoder = lib.PS3Vorbis_Open(music->spurs, header_list, &error);
    if (!music->decoder) {
        if (error == PS3VORBIS_ERROR_UNSUPPORTED) {
            return Mix_SetError("music_ps3vorbis: the SPU decoder doesn't take this stream");
        }
        return Mix_SetError("music_ps3vorbis: couldn't start the decoder (%d)", error);
    }
    return 0;
}

/* Where the stream starts: as vorbisfile, from the first audio page's
   granule position, less the audio of the packets on it */
static int FindStart(VORBIS_Music *music)
{
    int result;

    if (SeekFile(music, music->data_start) < 0) {
        return -1;
    }
    music->at_start = SDL_TRUE;
    music->anchored = SDL_FALSE;
    music->prev_blocksize = 0;
    music->packet_count = 0;
    do {
        result = ReadPackets(music);
    } while (result == 1 && music->packet_count == 0);
    if (result != 1) {
        return Mix_SetError("music_ps3vorbis: no audio in the stream");
    }
    music->start = music->packets[0].known ? music->packets[0].end : 0;
    if (music->start < 0) {
        music->start = 0; /* the audio before 0 is cut */
    }
    lib.ogg_stream_reset_serialno(&music->os, music->serial);
    return 0;
}

/* The end of the stream: the granule position of its last page. Files with
   more than one stream one after another are left to music_ogg.c. */
static int FindEnd(VORBIS_Music *music)
{
    ogg_page page;
    Sint64 pos = music->file_end;
    Sint64 offset;
    SDL_bool last = SDL_TRUE;

    while (pos > music->data_start) {
        Sint64 from = pos - VORBIS_END_SCAN;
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
                return Mix_SetError("music_ps3vorbis: more than one stream");
            }
            last_serial = serial;
        }
        if (last && last_serial != music->serial) {
            return Mix_SetError("music_ps3vorbis: more than one stream");
        }
        last = SDL_FALSE;
        if (found) {
            return 0;
        }
        pos = from;
    }
    return Mix_SetError("music_ps3vorbis: no audio in the stream");
}

/* Loop tags and other tags, as music_ogg.c reads them */
static void ReadComments(VORBIS_Music *music)
{
    vorbis_comment *vc = lib.PS3Vorbis_Comment(music->decoder);
    SDL_bool is_loop_length = SDL_FALSE;
    int i;

    for (i = 0; i < vc->comments; i++) {
        char *param = SDL_strdup(vc->user_comments[i]);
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
            music->loop_start = _Mix_ParseTime(value, music->rate);
        else if (SDL_strcasecmp(argument, "LOOPLENGTH") == 0) {
            music->loop_len = SDL_strtoll(value, NULL, 10);
            is_loop_length = SDL_TRUE;
        } else if (SDL_strcasecmp(argument, "LOOPEND") == 0) {
            music->loop_end = _Mix_ParseTime(value, music->rate);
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

static void *VORBIS_CreateFromRW(SDL_RWops *src, int freesrc)
{
    VORBIS_Music *music;
    vorbis_info *vi;
    Sint64 base, size;

    if (!SDL_GetHintBoolean(SDL_MIXER_HINT_PS3_SPU_DECODING, SDL_TRUE)) {
        Mix_SetError("music_ps3vorbis: SPU decoding is turned off");
        return NULL;
    }
    base = SDL_RWtell(src);
    size = SDL_RWsize(src);
    if (base < 0 || size <= base) {
        Mix_SetError("music_ps3vorbis: the stream can't seek");
        return NULL;
    }

    music = (VORBIS_Music *)SDL_calloc(1, sizeof(VORBIS_Music));
    if (!music) {
        SDL_OutOfMemory();
        return NULL;
    }
    music->src = src;
    music->volume = MIX_MAX_VOLUME;
    music->file_end = size;
    meta_tags_init(&music->tags);

    if (UseLibrary() < 0) {
        VORBIS_Delete(music);
        return NULL;
    }
    music->library = SDL_TRUE;
    lib.ogg_sync_init(&music->sync);
    music->sync_init = SDL_TRUE;
    lib.ogg_stream_init(&music->os, 0);
    music->os_init = SDL_TRUE;
    music->spurs = SDL_PS3AcquireSPURS();
    if (!music->spurs) {
        VORBIS_Delete(music);
        return NULL;
    }

    if (SeekFile(music, base) < 0 ||
        ReadHeaders(music) < 0 ||
        FindEnd(music) < 0 ||
        OpenDecoder(music) < 0 ||
        FindStart(music) < 0) {
        VORBIS_Delete(music);
        return NULL;
    }
    FreeHeaders(music);
    if (music->end < music->start) {
        music->end = music->start;
    }

    vi = lib.PS3Vorbis_Info(music->decoder);
    music->channels = vi->channels;
    music->rate = vi->rate;
    ReadComments(music);

    music->stream = SDL_NewAudioStream(AUDIO_S16SYS, (Uint8)music->channels, (int)music->rate,
                                       music_spec.format, music_spec.channels, music_spec.freq);
    if (!music->stream) {
        VORBIS_Delete(music);
        return NULL;
    }
    if (SeekSample(music, 0, SDL_TRUE) < 0) {
        VORBIS_Delete(music);
        return NULL;
    }
    music->freesrc = freesrc;
    return music;
}

static void VORBIS_SetVolume(void *context, int volume)
{
    VORBIS_Music *music = (VORBIS_Music *)context;
    music->volume = volume;
}

static int VORBIS_GetVolume(void *context)
{
    VORBIS_Music *music = (VORBIS_Music *)context;
    return music->volume;
}

static int VORBIS_Play(void *context, int play_count)
{
    VORBIS_Music *music = (VORBIS_Music *)context;
    music->play_count = play_count;
    return SeekSample(music, 0, SDL_TRUE);
}

static void VORBIS_Stop(void *context)
{
    VORBIS_Music *music = (VORBIS_Music *)context;
    SDL_AudioStreamClear(music->stream);
}

/* Takes the audio of the oldest packet the decoder has, and plays what of
   it comes after any seek's target and before the end (or the loop's end,
   when it then seeks back to the loop's start) */
static int TakePacket(VORBIS_Music *music)
{
    const VORBIS_Queued q = music->queued[music->queued_head];
    const short *pcm;
    const int frames = lib.PS3Vorbis_GetPcm(music->decoder, &pcm);
    SDL_bool looped = SDL_FALSE;

    if (frames < 0) {
        return Mix_SetError("music_ps3vorbis: the decoder failed (%d)", frames);
    }
    music->queued_head = (music->queued_head + 1) % PS3VORBIS_RING;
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
            Sint16 *samples = (Sint16 *)pcm + (from - first) * music->channels;
            const int count = (int)(to - from) * music->channels;

            remap_channels_vorbis_s16(samples, count, music->channels);
            if (SDL_AudioStreamPut(music->stream, samples, count * (int)sizeof(Sint16)) < 0) {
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

static int VORBIS_GetSome(void *context, void *data, int bytes, SDL_bool *done)
{
    VORBIS_Music *music = (VORBIS_Music *)context;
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
        if (VORBIS_Play(music, play_count) < 0) {
            return -1;
        }
    }
    return 0;
}

static int VORBIS_GetAudio(void *context, void *data, int bytes)
{
    VORBIS_Music *music = (VORBIS_Music *)context;
    return music_pcm_getaudio(context, data, bytes, music->volume, VORBIS_GetSome);
}

static int VORBIS_Seek(void *context, double position)
{
    VORBIS_Music *music = (VORBIS_Music *)context;
    return SeekSample(music, (Sint64)(position * music->rate), SDL_TRUE);
}

static double VORBIS_Tell(void *context)
{
    VORBIS_Music *music = (VORBIS_Music *)context;
    return (double)music->position / music->rate;
}

static double VORBIS_Duration(void *context)
{
    VORBIS_Music *music = (VORBIS_Music *)context;
    return (double)(music->end - music->start) / music->rate;
}

static double VORBIS_LoopStart(void *context)
{
    VORBIS_Music *music = (VORBIS_Music *)context;
    if (music->loop > 0) {
        return (double)music->loop_start / music->rate;
    }
    return -1.0;
}

static double VORBIS_LoopEnd(void *context)
{
    VORBIS_Music *music = (VORBIS_Music *)context;
    if (music->loop > 0) {
        return (double)music->loop_end / music->rate;
    }
    return -1.0;
}

static double VORBIS_LoopLength(void *context)
{
    VORBIS_Music *music = (VORBIS_Music *)context;
    if (music->loop > 0) {
        return (double)music->loop_len / music->rate;
    }
    return -1.0;
}

static const char *VORBIS_GetMetaTag(void *context, Mix_MusicMetaTag tag_type)
{
    VORBIS_Music *music = (VORBIS_Music *)context;
    return meta_tags_get(&music->tags, tag_type);
}

Mix_MusicInterface Mix_MusicInterface_PS3VORBIS =
{
    "PS3VORBIS",
    MIX_MUSIC_PS3VORBIS,
    MUS_OGG,
    SDL_FALSE,
    SDL_FALSE,

    NULL,   /* Load */
    NULL,   /* Open */
    VORBIS_CreateFromRW,
    NULL,   /* CreateFromFile */
    VORBIS_SetVolume,
    VORBIS_GetVolume,
    VORBIS_Play,
    NULL,   /* IsPlaying */
    VORBIS_GetAudio,
    NULL,   /* Jump */
    VORBIS_Seek,
    VORBIS_Tell,
    VORBIS_Duration,
    VORBIS_LoopStart,
    VORBIS_LoopEnd,
    VORBIS_LoopLength,
    VORBIS_GetMetaTag,
    NULL,   /* GetNumTracks */
    NULL,   /* StartTrack */
    NULL,   /* Pause */
    NULL,   /* Resume */
    VORBIS_Stop,
    VORBIS_Delete,
    NULL,   /* Close */
    VORBIS_PS3_Unload  /* Unload: Mix_Quit() */
};

#endif /* MUSIC_OGG_PS3VORBIS */

/* vi: set ts=4 sw=4 expandtab: */
