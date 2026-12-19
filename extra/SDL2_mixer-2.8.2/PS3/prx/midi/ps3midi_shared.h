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

/* What SDL_mixer's MIDI playback on the PS3 (src/codecs/music_ps3midi.c)
   and its SPU player (spu/ps3midi.spu.c) share. Both are big-endian, and
   only fixed-size types are used, so the layouts are the same on both. */

#ifndef PS3MIDI_SHARED_H
#define PS3MIDI_SHARED_H

#include <stdint.h>

#define PS3MIDI_MAX_FRAMES 4096        /* audio made at a time, at most */
#define PS3MIDI_RING       2           /* blocks of audio asked for at once, at most */
#define PS3MIDI_STACK      (16 * 1024) /* the SPU program's stack */

/* An instrument's sample, as Timidity's Sample, with where its data is */
typedef struct
{
    int32_t loop_start, loop_end, data_length;
    int32_t sample_rate, low_freq, high_freq, root_freq;
    int32_t envelope_rate[6], envelope_offset[6];
    float volume;
    uint32_t data;          /* 16-bit samples */
    uint32_t data_samples;  /* how many of them can be read */
    int32_t tremolo_sweep_increment, tremolo_phase_increment;
    int32_t vibrato_sweep_increment, vibrato_control_ratio;
    uint8_t tremolo_depth, vibrato_depth, modes;
    int8_t panning, note_to_use;
    uint8_t pad[3];
} PS3Midi_Sample;           /* 112 bytes */

/* An instrument: a 16 byte header, then its samples */
typedef struct
{
    uint32_t samples;
    uint32_t pad[3];
} PS3Midi_Instrument;

/* Each song has its own SPURS task, which plays it as Timidity does. The
   song's events and instruments stay where Timidity loaded them; the PPU
   asks for blocks of audio through a ring of descriptors, counting them in
   'submitted', and the task makes them in order, counting them in 'done'. */

typedef struct
{
    uint64_t ring;            /* PS3Midi_Desc[PS3MIDI_RING] */
    uint32_t submitted;       /* blocks asked for since the task started */
    uint32_t quit;
    uint64_t events;          /* Timidity's MidiEvent array */
    uint32_t event_count;
    int32_t rate;
    int32_t encoding;         /* Timidity's PE_* flags */
    int32_t format;           /* the SDL audio format to give */
    int32_t frames;           /* Timidity's buffer size: frames in a block */
    int32_t control_ratio;
    int32_t voices;
    int32_t drumchannels;
    int32_t default_program;
    uint32_t default_instrument; /* PS3Midi_Instrument, or 0 */
    uint64_t banks;           /* uint32_t[2][128]: tone banks, then drum sets;
                                 each a uint32_t[128] of PS3Midi_Instrument, or 0 */
    uint32_t pad[14];
} PS3Midi_Control;            /* 128 bytes */

#define PS3MIDI_STATUS_STARTING 0
#define PS3MIDI_STATUS_READY    1
#define PS3MIDI_STATUS_NO_ROOM  (-1) /* the song needs more local store than there is */

typedef struct
{
    uint32_t done;            /* blocks made since the task started */
    int32_t status;
    uint32_t ls_needed;       /* bytes of local store the song needs */
    uint32_t ls_free;         /* bytes there are */
    uint32_t pad[28];
} PS3Midi_Done;               /* 128 bytes */

#define PS3MIDI_DESC_START  1 /* start from the beginning first, as Timidity_Start() */
#define PS3MIDI_DESC_SEEK   2 /* go to 'seek' first, as Timidity_Seek() */
#define PS3MIDI_DESC_VOLUME 4 /* set the volume to 'volume' first, as Timidity_SetVolume() */

/* A block of audio */
typedef struct
{
    uint64_t out;             /* 16 byte aligned, with room for a multiple of 16 bytes */
    uint32_t flags;           /* PS3MIDI_DESC_* */
    int32_t seek;             /* the sample to go to */
    int32_t volume;
    /* Set by the SPU */
    uint32_t made;            /* frames made: fewer than a block at the end of the song */
    int32_t sample;           /* the song's sample after them */
    uint32_t playing;         /* 0 once the song has ended */
    uint32_t pad[4];
} PS3Midi_Desc;               /* 48 bytes */

typedef char PS3Midi_SampleSize[(sizeof(PS3Midi_Sample) == 112) ? 1 : -1];
typedef char PS3Midi_ControlSize[(sizeof(PS3Midi_Control) == 128) ? 1 : -1];
typedef char PS3Midi_DoneSize[(sizeof(PS3Midi_Done) == 128) ? 1 : -1];
typedef char PS3Midi_DescSize[(sizeof(PS3Midi_Desc) == 48) ? 1 : -1];

#endif /* PS3MIDI_SHARED_H */

/* vi: set ts=4 sw=4 expandtab: */
