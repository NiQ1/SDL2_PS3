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

#ifdef MUSIC_MID_PS3MIDI

/* MIDI playback on the PS3 with Timidity's player running on an SPU
   (PS3/prx/midi/spu/ps3midi.spu.c, which is in midi.sprx, loaded when
   it's first used), in SDL's SPURS instance (SDL_PS3AcquireSPURS()). Timidity loads the song and its instruments
   here, as music_timidity.c has it do, with the same configuration (which
   the TIMIDITY interface reads when it's opened); the SPU then plays the
   song from where Timidity loaded it, a block of Timidity's buffer size at
   a time, one block ahead of the audio being played.

   It plays as music_timidity.c does, with the same volume, seeking and
   looping. Buffer sizes over PS3MIDI_MAX_FRAMES, and everything when the
   hint SDL_MIXER_PS3_SPU_DECODING is "0", are left to music_timidity.c. */

#include "music_ps3midi.h"
#include "music_ps3adec.h" /* SDL_MIXER_HINT_PS3_SPU_DECODING */

#include "SDL_hints.h"
#include "SDL_loadso.h"
#include "SDL_system.h"

#include "timidity/timidity.h"
#include "timidity/options.h"
#include "timidity/common.h"
#include "timidity/instrum.h"
#include "timidity/output.h"

#include <stdlib.h>
#include <sys/timer.h>
#include <cell/spurs.h>
#include <ppu_intrinsics.h>

#include "ps3midi_shared.h"

#define MIDI_MODULE     "midi.sprx"
#define MIDI_PRIORITY   2       /* SPURS priority, after SDL's own audio work */
#define MIDI_CONTENTION 2       /* songs played at once at most */
#define MIDI_TIMEOUT_US 2000000
#define MIDI_POLL_US    100
#define MIDI_LS_SIZE    0x40000

typedef struct
{
    int play_count;
    int volume;
    MidiSong *song;
    SDL_AudioStream *stream;
    int channels;
    int frame_bytes;
    int frames;              /* in a block */
    SDL_bool playing;        /* as Timidity_IsActive() */

    /* Asking for audio */
    Uint32 flags;            /* PS3MIDI_DESC_* for the next block */
    Sint32 seek;
    Uint32 submitted;        /* blocks asked for */
    Uint32 taken;            /* blocks taken */
    const Uint8 *current;    /* what's left of the block being played */
    int current_left;
    Sint32 current_end;      /* the song's sample after it */
    Sint32 position;         /* the song's sample being played */

    /* The player */
    struct CellSpurs *spurs;
    CellSpursTaskset2 *taskset;
    CellSpursTaskId task;
    SDL_bool task_started;
    void *context;
    PS3Midi_Control *control;
    PS3Midi_Done *done;
    PS3Midi_Desc *ring;
    Uint8 *out[PS3MIDI_RING];
    Uint8 *instruments;      /* the instrument tables and sample headers */
    SDL_bool uses_module;    /* it has a reference to midi.sprx */
} MIDI_PS3Music;

/* midi.sprx, which has the SPU player, is loaded the first time a song
   uses it, and kept until Mix_Quit() (or until the last song using it is
   freed after that), as SDL_mixer keeps the libraries it loads: a game
   that needed it once will most likely need it again, and loading a module
   takes a while */
static void *module;
static const Uint8 *module_program;
static int module_users;
static SDL_SpinLock module_lock;
static SDL_bool module_kept;

static int UseModule(void)
{
    int result = 0;

    SDL_AtomicLock(&module_lock);
    if (module_users == 0) {
        module = SDL_LoadObject(MIDI_MODULE);
        module_program = module ? (const Uint8 *)SDL_LoadFunction(module, "PS3Midi_SPUProgram") : NULL;
        if (!module_program) {
            if (module) {
                SDL_UnloadObject(module);
                module = NULL;
            }
            result = -1;
        }
    }
    if (result == 0) {
        ++module_users;
        if (!module_kept) {
            module_kept = SDL_TRUE;
            ++module_users;
        }
    }
    SDL_AtomicUnlock(&module_lock);
    return result;
}

static void DoneWithModule(void)
{
    SDL_AtomicLock(&module_lock);
    if (module_users > 0 && --module_users == 0) {
        SDL_UnloadObject(module);
        module = NULL;
        module_program = NULL;
    }
    SDL_AtomicUnlock(&module_lock);
}

/* Mix_Quit(): the module is unloaded now, or when the last music using it
   is freed */
static void MIDI_PS3_Unload(void)
{
    SDL_bool kept;

    SDL_AtomicLock(&module_lock);
    kept = module_kept;
    module_kept = SDL_FALSE;
    SDL_AtomicUnlock(&module_lock);
    if (kept) {
        DoneWithModule();
    }
}

/* All the songs' tasks are in one taskset, which is there while any song
   is open */
static struct CellSpurs *shared_spurs;
static CellSpursTaskset2 *shared_taskset;
static int shared_users;
static SDL_SpinLock shared_lock;

static CellSpursTaskset2 *UseTaskset(struct CellSpurs *spurs)
{
    CellSpursTaskset2 *taskset = NULL;

    SDL_AtomicLock(&shared_lock);
    if (shared_users == 0) {
        CellSpursTasksetAttribute2 attr;

        shared_taskset = (CellSpursTaskset2 *)memalign(CELL_SPURS_TASKSET2_ALIGN, sizeof(CellSpursTaskset2));
        if (shared_taskset) {
            cellSpursTasksetAttribute2Initialize(&attr);
            attr.name = "SDL_mixer MIDI";
            SDL_memset(attr.priority, MIDI_PRIORITY, sizeof(attr.priority));
            attr.maxContention = MIDI_CONTENTION;
            if (cellSpursCreateTaskset2(spurs, shared_taskset, &attr) == CELL_OK) {
                shared_spurs = spurs;
            } else {
                free(shared_taskset);
                shared_taskset = NULL;
            }
        }
    }
    /* SDL keeps the same SPURS instance while anything uses it */
    if (shared_taskset && shared_spurs == spurs) {
        ++shared_users;
        taskset = shared_taskset;
    }
    SDL_AtomicUnlock(&shared_lock);
    return taskset;
}

static void DoneWithTaskset(void)
{
    SDL_AtomicLock(&shared_lock);
    if (--shared_users == 0) {
        cellSpursShutdownTaskset((CellSpursTaskset *)shared_taskset);
        cellSpursJoinTaskset((CellSpursTaskset *)shared_taskset);
        free(shared_taskset);
        shared_taskset = NULL;
        shared_spurs = NULL;
    }
    SDL_AtomicUnlock(&shared_lock);
}

/* Which parts of the local store a task's context save keeps: its
   writable data (the song) and its stack */
static SDL_bool GetSaveLsPattern(const Uint8 *elf, CellSpursTaskLsPattern *pattern)
{
    CellSpursTaskLsPattern part;
    Uint32 phoff;
    Uint16 phentsize, phnum, i;

    SDL_memcpy(&phoff, elf + 28, 4);
    SDL_memcpy(&phentsize, elf + 42, 2);
    SDL_memcpy(&phnum, elf + 44, 2);
    if (cellSpursTaskGenerateLsPattern(pattern, MIDI_LS_SIZE - PS3MIDI_STACK, PS3MIDI_STACK) != CELL_OK) {
        return SDL_FALSE;
    }
    for (i = 0; i < phnum; ++i) {
        const Uint8 *ph = elf + phoff + (Uint32)i * phentsize;
        Uint32 type, vaddr, memsz, flags, start, end;

        SDL_memcpy(&type, ph + 0, 4);
        SDL_memcpy(&vaddr, ph + 8, 4);
        SDL_memcpy(&memsz, ph + 20, 4);
        SDL_memcpy(&flags, ph + 24, 4);
        if (type != 1 /* PT_LOAD */ || !(flags & 2 /* PF_W */) || memsz == 0) {
            continue;
        }
        start = vaddr & ~2047U;
        end = (vaddr + memsz + 2047) & ~2047U;
        if (cellSpursTaskGenerateLsPattern(&part, start, end - start) != CELL_OK) {
            return SDL_FALSE;
        }
        pattern->u64[0] |= part.u64[0];
        pattern->u64[1] |= part.u64[1];
    }
    return SDL_TRUE;
}

static int Signal(MIDI_PS3Music *music)
{
    __sync();
    if (cellSpursSendSignal((CellSpursTaskset *)music->taskset, music->task) != CELL_OK) {
        return Mix_SetError("music_ps3midi: couldn't wake the SPU player");
    }
    return 0;
}

/* Waits for the task to have made count blocks */
static int WaitDone(MIDI_PS3Music *music, Uint32 count)
{
    int waited = 0;

    while ((Sint32)(((volatile PS3Midi_Done *)music->done)->done - count) < 0) {
        if (waited >= MIDI_TIMEOUT_US) {
            return Mix_SetError("music_ps3midi: the SPU player stopped");
        }
        sys_timer_usleep(MIDI_POLL_US);
        waited += MIDI_POLL_US;
    }
    __lwsync(); /* the audio is read after the SPU wrote it */
    return 0;
}

static int StartTask(MIDI_PS3Music *music)
{
    CellSpursTaskAttribute2 attr;
    CellSpursTaskArgument args;
    Uint32 context_size;
    int waited = 0;

    music->taskset = UseTaskset(music->spurs);
    if (!music->taskset) {
        return Mix_SetError("music_ps3midi: couldn't make a SPURS taskset");
    }
    cellSpursTaskAttribute2Initialize(&attr);
    if (!GetSaveLsPattern(module_program, &attr.lsPattern) ||
        cellSpursTaskGetContextSaveAreaSize(&context_size, &attr.lsPattern) != CELL_OK) {
        return Mix_SetError("music_ps3midi: bad SPU program");
    }
    music->context = memalign(CELL_SPURS_TASK_CONTEXT_ALIGN, context_size);
    if (!music->context) {
        return SDL_OutOfMemory();
    }
    attr.sizeContext = context_size;
    attr.eaContext = (uint64_t)(uintptr_t)music->context;
    attr.name = "SDL_mixer MIDI";
    SDL_zero(args);
    args.u64[0] = (uint64_t)(uintptr_t)music->control;
    args.u64[1] = (uint64_t)(uintptr_t)music->done;
    if (cellSpursCreateTask2(music->taskset, &music->task, module_program, &args, &attr) != CELL_OK) {
        return Mix_SetError("music_ps3midi: couldn't make a SPURS task");
    }
    music->task_started = SDL_TRUE;

    /* It says whether the song fits */
    if (Signal(music) < 0) {
        return -1;
    }
    while (((volatile PS3Midi_Done *)music->done)->status == PS3MIDI_STATUS_STARTING) {
        if (waited >= MIDI_TIMEOUT_US) {
            return Mix_SetError("music_ps3midi: the SPU player didn't start");
        }
        sys_timer_usleep(MIDI_POLL_US);
        waited += MIDI_POLL_US;
    }
    __lwsync();
    if (music->done->status != PS3MIDI_STATUS_READY) {
        return Mix_SetError("music_ps3midi: the song needs %u bytes of SPU local store, which has %u",
                            music->done->ls_needed, music->done->ls_free);
    }
    return 0;
}

static void StopTask(MIDI_PS3Music *music)
{
    int i;

    if (music->task_started) {
        int exit_code, waited = 0;

        music->control->quit = 1;
        Signal(music);
        while (cellSpursTryJoinTask2(music->taskset, music->task, &exit_code) != CELL_OK) {
            if (waited >= MIDI_TIMEOUT_US) {
                /* It never ran: leave everything it uses (and the taskset,
                   the song and the module) rather than wait forever */
                music->taskset = NULL;
                music->uses_module = SDL_FALSE;
                music->context = NULL;
                music->control = NULL;
                music->done = NULL;
                music->ring = NULL;
                music->instruments = NULL;
                music->song = NULL;
                for (i = 0; i < PS3MIDI_RING; ++i) {
                    music->out[i] = NULL;
                }
                break;
            }
            sys_timer_usleep(MIDI_POLL_US);
            waited += MIDI_POLL_US;
        }
        music->task_started = SDL_FALSE;
    }
    if (music->taskset) {
        DoneWithTaskset();
        music->taskset = NULL;
    }
}

/* The instruments as the SPU reads them: which instrument each program
   of each bank has, and each instrument's sample headers, with where
   their data is */
static Uint32 InstrumentSize(const Instrument *ip)
{
    if (!ip || ip == MAGIC_LOAD_INSTRUMENT) {
        return 0;
    }
    return (Uint32)sizeof(PS3Midi_Instrument) + (Uint32)ip->samples * (Uint32)sizeof(PS3Midi_Sample);
}

static Uint32 PutInstrument(Uint8 *base, Uint32 *used, const Instrument *ip)
{
    PS3Midi_Instrument *out;
    PS3Midi_Sample *ps;
    int i, j;

    if (!InstrumentSize(ip)) {
        return 0;
    }
    out = (PS3Midi_Instrument *)(base + *used);
    *used += InstrumentSize(ip);
    SDL_zerop(out);
    out->samples = (uint32_t)ip->samples;
    ps = (PS3Midi_Sample *)(out + 1);
    for (i = 0; i < ip->samples; ++i, ++ps) {
        const Sample *sp = &ip->sample[i];

        SDL_zerop(ps);
        ps->loop_start = sp->loop_start;
        ps->loop_end = sp->loop_end;
        ps->data_length = sp->data_length;
        ps->sample_rate = sp->sample_rate;
        ps->low_freq = sp->low_freq;
        ps->high_freq = sp->high_freq;
        ps->root_freq = sp->root_freq;
        for (j = 0; j < 6; ++j) {
            ps->envelope_rate[j] = sp->envelope_rate[j];
            ps->envelope_offset[j] = sp->envelope_offset[j];
        }
        ps->volume = sp->volume;
        ps->data = (uint32_t)(uintptr_t)sp->data;
        /* Timidity's instrum.c gives loaded data two samples more, and
           pre-resampled data one */
        ps->data_samples = (uint32_t)(sp->data_length >> FRACTION_BITS) + (sp->sample_rate ? 2 : 1);
        ps->tremolo_sweep_increment = sp->tremolo_sweep_increment;
        ps->tremolo_phase_increment = sp->tremolo_phase_increment;
        ps->vibrato_sweep_increment = sp->vibrato_sweep_increment;
        ps->vibrato_control_ratio = sp->vibrato_control_ratio;
        ps->tremolo_depth = sp->tremolo_depth;
        ps->vibrato_depth = sp->vibrato_depth;
        ps->modes = sp->modes;
        ps->panning = sp->panning;
        ps->note_to_use = sp->note_to_use;
    }
    return (Uint32)(uintptr_t)out;
}

static int ExportInstruments(MIDI_PS3Music *music)
{
    MidiSong *song = music->song;
    Uint32 size = 2 * MAXBANK * sizeof(Uint32), used, *banks;
    int drums, b, i;

    for (drums = 0; drums < 2; ++drums) {
        for (b = 0; b < MAXBANK; ++b) {
            const ToneBank *bank = drums ? song->drumset[b] : song->tonebank[b];
            if (bank) {
                size += 128 * sizeof(Uint32);
                for (i = 0; i < 128; ++i) {
                    size += InstrumentSize(bank->instrument[i]);
                }
            }
        }
    }
    size += InstrumentSize(song->default_instrument);

    music->instruments = (Uint8 *)memalign(128, size);
    if (!music->instruments) {
        return SDL_OutOfMemory();
    }
    banks = (Uint32 *)music->instruments;
    used = 2 * MAXBANK * sizeof(Uint32);
    for (drums = 0; drums < 2; ++drums) {
        for (b = 0; b < MAXBANK; ++b) {
            const ToneBank *bank = drums ? song->drumset[b] : song->tonebank[b];
            Uint32 *table;

            banks[drums * MAXBANK + b] = 0;
            if (!bank) {
                continue;
            }
            table = (Uint32 *)(music->instruments + used);
            used += 128 * sizeof(Uint32);
            banks[drums * MAXBANK + b] = (Uint32)(uintptr_t)table;
            for (i = 0; i < 128; ++i) {
                table[i] = PutInstrument(music->instruments, &used, bank->instrument[i]);
            }
        }
    }
    music->control->default_instrument = PutInstrument(music->instruments, &used, song->default_instrument);
    music->control->banks = (uint64_t)(uintptr_t)music->instruments;
    return 0;
}

/* Asks for the next block of audio */
static int Submit(MIDI_PS3Music *music)
{
    PS3Midi_Desc *desc = &music->ring[music->submitted % PS3MIDI_RING];

    SDL_zerop(desc);
    desc->out = (uint64_t)(uintptr_t)music->out[music->submitted % PS3MIDI_RING];
    desc->flags = music->flags;
    desc->seek = music->seek;
    desc->volume = music->volume;
    music->flags = 0;
    ++music->submitted;
    music->control->submitted = music->submitted;
    return Signal(music);
}

/* Forgets the audio asked for */
static int Discard(MIDI_PS3Music *music)
{
    if (WaitDone(music, music->submitted) < 0) {
        return -1;
    }
    music->taken = music->submitted;
    music->current_left = 0;
    return 0;
}

/* Takes the next block of audio, and asks for the one after it */
static int TakeBlock(MIDI_PS3Music *music)
{
    const PS3Midi_Desc *desc;

    if (music->taken == music->submitted && Submit(music) < 0) {
        return -1;
    }
    if (WaitDone(music, music->taken + 1) < 0) {
        return -1;
    }
    desc = &music->ring[music->taken % PS3MIDI_RING];
    music->current = music->out[music->taken % PS3MIDI_RING];
    music->current_left = (int)desc->made * music->frame_bytes;
    music->current_end = desc->sample;
    music->position = desc->sample - (Sint32)desc->made;
    music->playing = desc->playing ? SDL_TRUE : SDL_FALSE;
    ++music->taken;

    if (desc->made == (Uint32)music->frames && desc->playing) {
        if (Submit(music) < 0) {
            return -1;
        }
    }
    return (int)desc->made;
}

static int MIDI_PS3_Play(void *context, int play_count);

static void MIDI_PS3_Delete(void *context)
{
    MIDI_PS3Music *music = (MIDI_PS3Music *)context;
    int i;

    StopTask(music);
    if (music->uses_module) {
        DoneWithModule();
    }
    if (music->spurs) {
        SDL_PS3ReleaseSPURS();
    }
    free(music->context);
    free(music->control);
    free(music->done);
    free(music->ring);
    for (i = 0; i < PS3MIDI_RING; ++i) {
        free(music->out[i]);
    }
    free(music->instruments);
    if (music->song) {
        Timidity_FreeSong(music->song);
    }
    if (music->stream) {
        SDL_FreeAudioStream(music->stream);
    }
    SDL_free(music);
}

/* Timidity reads its configuration when the TIMIDITY interface is opened */
static SDL_bool TimidityOpened(void)
{
    int i;

    for (i = 0; i < get_num_music_interfaces(); ++i) {
        const Mix_MusicInterface *interface = get_music_interface(i);
        if (interface->api == MIX_MUSIC_TIMIDITY) {
            return interface->opened;
        }
    }
    return SDL_FALSE;
}

static void *MIDI_PS3_CreateFromRW(SDL_RWops *src, int freesrc)
{
    MIDI_PS3Music *music;
    SDL_AudioSpec spec;
    int i;

    if (!SDL_GetHintBoolean(SDL_MIXER_HINT_PS3_SPU_DECODING, SDL_TRUE)) {
        Mix_SetError("music_ps3midi: SPU decoding is turned off");
        return NULL;
    }
    if (!TimidityOpened()) {
        Mix_SetError("music_ps3midi: Timidity isn't set up");
        return NULL;
    }
    SDL_memcpy(&spec, &music_spec, sizeof(spec));
    if (spec.samples > PS3MIDI_MAX_FRAMES || spec.samples < 1) {
        Mix_SetError("music_ps3midi: the buffer is too big for the SPU player");
        return NULL;
    }

    music = (MIDI_PS3Music *)SDL_calloc(1, sizeof(MIDI_PS3Music));
    if (!music) {
        SDL_OutOfMemory();
        return NULL;
    }
    music->volume = MIX_MAX_VOLUME;

    /* As music_timidity.c */
    if (spec.channels > 2) {
        spec.channels = 2;
        music->stream = SDL_NewAudioStream(spec.format, spec.channels, spec.freq,
                                           music_spec.format, music_spec.channels, music_spec.freq);
        if (!music->stream) {
            MIDI_PS3_Delete(music);
            return NULL;
        }
    }
    music->song = Timidity_LoadSong(src, &spec);
    if (!music->song) {
        MIDI_PS3_Delete(music);
        return NULL;
    }
    music->channels = spec.channels;
    music->frames = spec.samples;
    music->frame_bytes = (SDL_AUDIO_BITSIZE(spec.format) / 8) * spec.channels;

    music->control = (PS3Midi_Control *)memalign(128, sizeof(PS3Midi_Control));
    music->done = (PS3Midi_Done *)memalign(128, sizeof(PS3Midi_Done));
    music->ring = (PS3Midi_Desc *)memalign(128, PS3MIDI_RING * sizeof(PS3Midi_Desc));
    for (i = 0; i < PS3MIDI_RING; ++i) {
        music->out[i] = (Uint8 *)memalign(128, ((size_t)music->frames * music->frame_bytes + 15) & ~(size_t)15);
    }
    if (!music->control || !music->done || !music->ring || !music->out[0] || !music->out[1]) {
        SDL_OutOfMemory();
        MIDI_PS3_Delete(music);
        return NULL;
    }
    SDL_zerop(music->control);
    SDL_zerop(music->done);
    music->control->ring = (uint64_t)(uintptr_t)music->ring;
    music->control->events = (uint64_t)(uintptr_t)music->song->events;
    music->control->event_count = (uint32_t)music->song->groomed_event_count;
    music->control->rate = music->song->rate;
    music->control->encoding = music->song->encoding;
    music->control->format = spec.format;
    music->control->frames = music->frames;
    music->control->control_ratio = music->song->control_ratio;
    music->control->voices = music->song->voices;
    music->control->drumchannels = music->song->drumchannels;
    music->control->default_program = music->song->default_program;
    if (ExportInstruments(music) < 0) {
        MIDI_PS3_Delete(music);
        return NULL;
    }

    if (UseModule() < 0) {
        MIDI_PS3_Delete(music);
        return NULL;
    }
    music->uses_module = SDL_TRUE;
    music->spurs = SDL_PS3AcquireSPURS();
    if (!music->spurs || StartTask(music) < 0) {
        MIDI_PS3_Delete(music);
        return NULL;
    }

    if (freesrc) {
        SDL_RWclose(src);
    }
    return music;
}

static void MIDI_PS3_SetVolume(void *context, int volume)
{
    MIDI_PS3Music *music = (MIDI_PS3Music *)context;
    music->volume = volume;
    music->flags |= PS3MIDI_DESC_VOLUME;
}

static int MIDI_PS3_GetVolume(void *context)
{
    MIDI_PS3Music *music = (MIDI_PS3Music *)context;
    return music->volume;
}

static int MIDI_PS3_Play(void *context, int play_count)
{
    MIDI_PS3Music *music = (MIDI_PS3Music *)context;

    if (Discard(music) < 0) {
        return -1;
    }
    music->play_count = play_count;
    music->flags = (music->flags & PS3MIDI_DESC_VOLUME) | PS3MIDI_DESC_START;
    music->position = 0;
    music->playing = SDL_TRUE;
    return 0;
}

static SDL_bool MIDI_PS3_IsPlaying(void *context)
{
    MIDI_PS3Music *music = (MIDI_PS3Music *)context;
    return music->playing;
}

/* Gives what's left of the block being played */
static int TakeCurrent(MIDI_PS3Music *music, void *data, int bytes)
{
    const int amount = SDL_min(bytes, music->current_left);

    SDL_memcpy(data, music->current, (size_t)amount);
    music->current += amount;
    music->current_left -= amount;
    music->position += amount / music->frame_bytes;
    return amount;
}

/* As music_timidity.c's TIMIDITY_GetSome() */
static int MIDI_PS3_GetSome(void *context, void *data, int bytes, SDL_bool *done)
{
    MIDI_PS3Music *music = (MIDI_PS3Music *)context;
    int filled, amount;

    if (music->stream) {
        filled = SDL_AudioStreamGet(music->stream, data, bytes);
        if (filled != 0) {
            return filled;
        }
    }

    if (music->current_left > 0 && !music->stream) {
        return TakeCurrent(music, data, bytes);
    }

    if (!music->play_count) {
        /* All done */
        *done = SDL_TRUE;
        return 0;
    }

    if (!music->playing) {
        amount = 0;
    } else {
        amount = TakeBlock(music);
        if (amount < 0) {
            return -1;
        }
    }
    if (amount < music->frames) {
        if (music->play_count == 1) {
            /* We didn't consume anything and we're done */
            music->play_count = 0;
        } else {
            int play_count = -1;
            const Uint8 *current = music->current;
            const int current_left = music->current_left;
            const Sint32 position = music->position;

            if (music->play_count > 0) {
                play_count = (music->play_count - 1);
            }
            if (MIDI_PS3_Play(music, play_count) < 0) {
                return -1;
            }
            /* The end of the song is still to be played */
            music->current = current;
            music->current_left = current_left;
            music->position = position;
        }
    }
    if (music->stream) {
        if (music->current_left > 0 &&
            SDL_AudioStreamPut(music->stream, music->current, music->current_left) < 0) {
            return -1;
        }
        music->position += music->current_left / music->frame_bytes;
        music->current_left = 0;
        /* We'll pick it up from the stream next time around */
        return 0;
    }
    if (music->current_left > 0) {
        return TakeCurrent(music, data, bytes);
    }
    return 0;
}

static int MIDI_PS3_GetAudio(void *context, void *data, int bytes)
{
    return music_pcm_getaudio(context, data, bytes, MIX_MAX_VOLUME, MIDI_PS3_GetSome);
}

/* As Timidity_Seek() */
static int MIDI_PS3_Seek(void *context, double position)
{
    MIDI_PS3Music *music = (MIDI_PS3Music *)context;
    const Uint32 ms = (Uint32)(position * 1000);

    if (Discard(music) < 0) {
        return -1;
    }
    music->seek = (Sint32)((ms * (Uint32)(music->song->rate / 100)) / 10);
    music->flags |= PS3MIDI_DESC_SEEK;
    music->position = music->seek;
    if (music->stream) {
        SDL_AudioStreamClear(music->stream);
    }
    return 0;
}

/* As Timidity_GetSongTime(), for the audio being played */
static double MIDI_PS3_Tell(void *context)
{
    MIDI_PS3Music *music = (MIDI_PS3Music *)context;
    const Sint32 rate = music->song->rate;
    Uint32 ms = (Uint32)(music->position / rate) * 1000;

    ms += (Uint32)(music->position % rate) * 1000 / (Uint32)rate;
    return ms / 1000.0;
}

static double MIDI_PS3_Duration(void *context)
{
    MIDI_PS3Music *music = (MIDI_PS3Music *)context;
    return Timidity_GetSongLength(music->song) / 1000.0;
}

static void MIDI_PS3_Stop(void *context)
{
    MIDI_PS3Music *music = (MIDI_PS3Music *)context;
    music->playing = SDL_FALSE;
}

Mix_MusicInterface Mix_MusicInterface_PS3MIDI =
{
    "PS3MIDI",
    MIX_MUSIC_PS3MIDI,
    MUS_MID,
    SDL_FALSE,
    SDL_FALSE,

    NULL,   /* Load */
    NULL,   /* Open: Timidity is set up by the TIMIDITY interface */
    MIDI_PS3_CreateFromRW,
    NULL,   /* CreateFromFile */
    MIDI_PS3_SetVolume,
    MIDI_PS3_GetVolume,
    MIDI_PS3_Play,
    MIDI_PS3_IsPlaying,
    MIDI_PS3_GetAudio,
    NULL,   /* Jump */
    MIDI_PS3_Seek,
    MIDI_PS3_Tell,
    MIDI_PS3_Duration,
    NULL,   /* LoopStart */
    NULL,   /* LoopEnd */
    NULL,   /* LoopLength */
    NULL,   /* GetMetaTag */
    NULL,   /* GetNumTracks */
    NULL,   /* StartTrack */
    NULL,   /* Pause */
    NULL,   /* Resume */
    MIDI_PS3_Stop,
    MIDI_PS3_Delete,
    NULL,   /* Close */
    MIDI_PS3_Unload  /* Unload: Mix_Quit() */
};

#endif /* MUSIC_MID_PS3MIDI */

/* vi: set ts=4 sw=4 expandtab: */
