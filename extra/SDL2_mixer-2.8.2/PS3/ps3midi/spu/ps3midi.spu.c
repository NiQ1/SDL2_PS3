/*
    TiMidity -- Experimental MIDI to WAVE converter
    Copyright (C) 1995 Tuukka Toivonen <toivonen@clinet.fi>

    This program is free software; you can redistribute it and/or modify
    it under the terms of the Perl Artistic License, available in COPYING.

    ps3midi.spu.c -- Timidity's player (playmidi.c and resample.c), changed
    to run as a SPURS task on the PS3's SPU for SDL_mixer (see
    src/codecs/music_ps3midi.c).
*/

/* One task for each song. The song's events and its instruments' samples
   stay in main memory, where Timidity loaded them, and are read from there
   as they're needed: the events a few hundred at a time, an instrument's
   sample headers when a note starts, and its sample data through a window
   that follows the voice being resampled. Everything else is Timidity's
   own: mix.c (envelopes, tremolo, mixing), tables.c and output.c are built
   unchanged, and this is playmidi.c and resample.c with only the reading
   changed. The voices and channels stay in the local store, where the
   task's context save keeps them between blocks of audio.

   The PPU asks for blocks of Timidity's buffer size, so the mixing is split
   at the same places as Timidity splits it (event times and buffer ends),
   which matters for notes cut short (ramp_out() fades them over the rest of
   the part being mixed, up to 20 samples). */

#include <stdint.h>
#include <stdlib.h> /* CELL_SPU_LS_PARAM */
#include <string.h>
#include <spu_intrinsics.h>
#include <spu_mfcio.h>
#include <cell/spurs/task.h>

#include "SDL.h"

#include "timidity.h"
#include "options.h"
#include "common.h"
#include "instrum.h"
#include "playmidi.h"
#include "output.h"
#include "mix.h"
#include "resample.h"
#include "tables.h"

#include "../ps3midi_shared.h"

/* No heap, a stack of PS3MIDI_STACK bytes (it takes only a number); the
   rest of the LS is the volatile area */
CELL_SPU_LS_PARAM(0, 16 * 1024);

#define DMA_MAX          16384
#define WINDOW           8192 /* samples of an instrument's data in the local store */
#define EVENT_WINDOW     256  /* events in the local store */
#define INSTRUMENT_CHUNK 16   /* sample headers read at a time when choosing one */

#define PRECALC_LOOP_COUNT(start, end, incr) (((end) - (start) + (incr) - 1) / (incr))

static PS3Midi_Control control __attribute__((aligned(128)));
static PS3Midi_Done done __attribute__((aligned(128)));
static PS3Midi_Desc desc __attribute__((aligned(16)));

/* The song, as Timidity has it; the voices' samples are copies of the
   instruments' sample headers, with 'data' where the data is in main
   memory */
static MidiSong song __attribute__((aligned(16)));
static Sample voice_sample[MAX_VOICES];
static Uint32 voice_readable[MAX_VOICES]; /* samples of the data that can be read */
static Uint32 current_event;              /* index of Timidity's current_event */
static void (*write_out)(void *dp, Sint32 *lp, Sint32 c);
static int frame_bytes;

/* In the volatile area, so nothing in them lasts past a wait */
static Sint32 *mix_buffer;
static sample_t *resample_buffer;
static Uint8 *window_raw;
static Uint8 *events_raw;
static Uint8 *instrument_raw;
static Uint8 *scratch;

static const sample_t *window_base; /* window_base[i] is sample i of the data */
static Uint32 window_data;          /* which data is in the window, 0 for none */
static Sint32 window_first;
static const MidiEvent *event_base; /* event_base[i] is event i */
static Uint32 event_first, event_count;

/********************************** DMA ***********************************/

static void Wait(void)
{
    mfc_write_tag_mask(1);
    mfc_read_tag_status_all();
}

static void Get(void *ls, uint64_t ea, uint32_t size)
{
    uint8_t *p = (uint8_t *)ls;

    while (size) {
        const uint32_t n = size < DMA_MAX ? size : DMA_MAX;
        mfc_get(p, ea, n, 0, 0, 0);
        p += n;
        ea += n;
        size -= n;
    }
    Wait();
}

static void Put(const void *ls, uint64_t ea, uint32_t size)
{
    const uint8_t *p = (const uint8_t *)ls;

    while (size) {
        const uint32_t n = size < DMA_MAX ? size : DMA_MAX;
        mfc_put((void *)p, ea, n, 0, 0, 0);
        p += n;
        ea += n;
        size -= n;
    }
    Wait();
}

/* Reads size bytes from anywhere, by the 16 byte blocks they're in, into
   buf (which has room for 32 bytes more); returns where they are in it */
static const void *GetAny(Uint8 *buf, uint64_t ea, uint32_t size)
{
    const uint32_t skip = (uint32_t)ea & 15;

    Get(buf, ea - skip, (skip + size + 15) & ~15U);
    return buf + skip;
}

static Uint32 Get32(uint64_t ea)
{
    Uint32 value;

    memcpy(&value, GetAny(scratch, ea, 4), 4);
    return value;
}

/********************************* events *********************************/

/* Timidity's song->events[i]; past the end is the last event (ME_EOT) */
static const MidiEvent *Event(Uint32 i)
{
    if (i >= control.event_count) {
        i = control.event_count - 1;
    }
    if (i < event_first || i >= event_first + event_count) {
        Uint32 n = control.event_count - i;

        if (n > EVENT_WINDOW) {
            n = EVENT_WINDOW;
        }
        event_base = (const MidiEvent *)GetAny(events_raw, control.events + (uint64_t)i * sizeof(MidiEvent),
                                               n * sizeof(MidiEvent)) - i;
        event_first = i;
        event_count = n;
    }
    return &event_base[i];
}

/******************************* instruments ******************************/

/* song->tonebank[bank]->instrument[program], or the drum set's; 0 for none
   (Timidity would stop on a bank it doesn't have) */
static Uint32 GetInstrument(int drums, int bank, int program)
{
    const Uint32 table = Get32(control.banks + (uint64_t)((drums ? 128 : 0) + bank) * 4);

    if (!table) {
        return 0;
    }
    return Get32((uint64_t)table + (uint64_t)program * 4);
}

static const PS3Midi_Sample *GetSamples(Uint32 instrument, int first, int count)
{
    Get(instrument_raw, (uint64_t)instrument + sizeof(PS3Midi_Instrument) + (uint64_t)first * sizeof(PS3Midi_Sample),
        (uint32_t)count * sizeof(PS3Midi_Sample));
    return (const PS3Midi_Sample *)instrument_raw;
}

static int InstrumentSamples(Uint32 instrument)
{
    const PS3Midi_Instrument *ip = (const PS3Midi_Instrument *)GetAny(scratch, instrument, sizeof(PS3Midi_Instrument));
    return (int)ip->samples;
}

/* Gives voice v the sample */
static void UseSample(int v, const PS3Midi_Sample *ps)
{
    Sample *sp = &voice_sample[v];
    int i;

    sp->loop_start = ps->loop_start;
    sp->loop_end = ps->loop_end;
    sp->data_length = ps->data_length;
    sp->sample_rate = ps->sample_rate;
    sp->low_freq = ps->low_freq;
    sp->high_freq = ps->high_freq;
    sp->root_freq = ps->root_freq;
    for (i = 0; i < 6; ++i) {
        sp->envelope_rate[i] = ps->envelope_rate[i];
        sp->envelope_offset[i] = ps->envelope_offset[i];
    }
    sp->volume = ps->volume;
    sp->data = (sample_t *)(uintptr_t)ps->data;
    sp->tremolo_sweep_increment = ps->tremolo_sweep_increment;
    sp->tremolo_phase_increment = ps->tremolo_phase_increment;
    sp->vibrato_sweep_increment = ps->vibrato_sweep_increment;
    sp->vibrato_control_ratio = ps->vibrato_control_ratio;
    sp->tremolo_depth = ps->tremolo_depth;
    sp->vibrato_depth = ps->vibrato_depth;
    sp->modes = ps->modes;
    sp->panning = ps->panning;
    sp->note_to_use = ps->note_to_use;
    voice_readable[v] = ps->data_samples;
    song.voice[v].sample = sp;
}

/****************************** sample data *******************************/

/* Voice v's sample data from sample lo to sample hi, which are fewer than
   WINDOW - 8; past what can be read, it's silence */
static const sample_t *Window(int v, Sint32 lo, Sint32 hi)
{
    const Uint32 data = (Uint32)(uintptr_t)voice_sample[v].data;
    const Uint32 readable = voice_readable[v];
    sample_t *buf;
    Sint32 n;

    if (data == window_data && lo >= window_first && hi < window_first + WINDOW) {
        return window_base;
    }
    if (lo < 0) {
        lo = 0;
    }
    lo &= ~7;
    n = (lo < (Sint32)readable) ? (Sint32)readable - lo : 0;
    if (n > WINDOW) {
        n = WINDOW;
    }
    if (n > 0) {
        buf = (sample_t *)GetAny(window_raw, (uint64_t)data + (uint64_t)lo * sizeof(sample_t), (uint32_t)n * sizeof(sample_t));
    } else {
        buf = (sample_t *)window_raw;
    }
    if (n < WINDOW) {
        memset(buf + n, 0, (size_t)(WINDOW - n) * sizeof(sample_t));
    }
    window_data = data;
    window_first = lo;
    window_base = buf - lo;
    return window_base;
}

static sample_t DataSample(int v, Sint32 i)
{
    return Window(v, i, i)[i];
}

/* The linear interpolation of Timidity's resampling loops, i times */
static sample_t *Interpolate(sample_t *dest, int v, Sint32 *ofsptr, Sint32 incr, Sint32 i)
{
    const Sint32 step = incr < 0 ? -incr : (incr ? incr : 1);
    const Sint64 most = ((Sint64)(WINDOW - 16) << FRACTION_BITS) / step;
    Sint32 ofs = *ofsptr;

    while (i > 0) {
        const Sint32 n = (i < most) ? i : (most > 0 ? (Sint32)most : 1);
        const Sint32 first = ofs >> FRACTION_BITS;
        const Sint32 last = (Sint32)(((Sint64)ofs + (Sint64)(n - 1) * incr) >> FRACTION_BITS);
        const sample_t *src = Window(v, first < last ? first : last, (first < last ? last : first) + 1);
        sample_t v1, v2;
        Sint32 j;

        for (j = 0; j < n; j++) {
            v1 = src[ofs >> FRACTION_BITS];
            v2 = src[(ofs >> FRACTION_BITS) + 1];
            *dest++ = v1 + (((v2 - v1) * (ofs & FRACTION_MASK)) >> FRACTION_BITS);
            ofs += incr;
        }
        i -= n;
    }
    *ofsptr = ofs;
    return dest;
}

/******************************* resample.c *******************************/

/*************** resampling with fixed increment *****************/

static sample_t *rs_plain(MidiSong *song, int v, Sint32 *countptr)
{
  /* Play sample until end, then free the voice. */

  Voice
    *vp=&(song->voice[v]);
  sample_t
    *dest=song->resample_buffer;
  Sint32
    ofs=vp->sample_offset,
    incr=vp->sample_increment,
    le=vp->sample->data_length,
    count=*countptr;
  Sint32 i;

  if (incr<0) incr = -incr; /* In case we're coming out of a bidir loop */

  /* Precalc how many times we should go through the loop.
     NOTE: Assumes that incr > 0 and that ofs <= le */
  i = PRECALC_LOOP_COUNT(ofs, le, incr);

  if (i > count)
    {
      i = count;
      count = 0;
    }
  else count -= i;

  dest = Interpolate(dest, v, &ofs, incr, i);

  if (ofs >= le)
    {
      if (ofs == le)
	*dest++ = DataSample(v, (ofs>>FRACTION_BITS)-1)/2;
      vp->status=VOICE_FREE;
      *countptr-=count+1;
    }

  vp->sample_offset=ofs; /* Update offset */
  return song->resample_buffer;
}

static sample_t *rs_loop(MidiSong *song, int v, Voice *vp, Sint32 count)
{
  /* Play sample until end-of-loop, skip back and continue. */

  Sint32
    ofs=vp->sample_offset,
    incr=vp->sample_increment,
    le=vp->sample->loop_end,
    ll=le - vp->sample->loop_start;
  sample_t
    *dest=song->resample_buffer;
  Sint32 i;

  while (count)
    {
      while (ofs >= le)
	ofs -= ll;
      /* Precalc how many times we should go through the loop */
      i = PRECALC_LOOP_COUNT(ofs, le, incr);
      if (i > count)
	{
	  i = count;
	  count = 0;
	}
      else count -= i;
      dest = Interpolate(dest, v, &ofs, incr, i);
    }

  vp->sample_offset=ofs; /* Update offset */
  return song->resample_buffer;
}

static sample_t *rs_bidir(MidiSong *song, int v, Voice *vp, Sint32 count)
{
  Sint32
    ofs=vp->sample_offset,
    incr=vp->sample_increment,
    le=vp->sample->loop_end,
    ls=vp->sample->loop_start;
  sample_t
    *dest=song->resample_buffer;
  Sint32
    le2 = le<<1,
    ls2 = ls<<1,
    i;
  /* Play normally until inside the loop region */

  if (incr > 0 && ofs < ls)
    {
      /* NOTE: Assumes that incr > 0, which is NOT always the case
	 when doing bidirectional looping.  I have yet to see a case
	 where both ofs <= ls AND incr < 0, however. */
      i = PRECALC_LOOP_COUNT(ofs, ls, incr);
      if (i > count)
	{
	  i = count;
	  count = 0;
	}
      else count -= i;
      dest = Interpolate(dest, v, &ofs, incr, i);
    }

  /* Then do the bidirectional looping */
  while(count)
    {
      /* Precalc how many times we should go through the loop */
      i = PRECALC_LOOP_COUNT(ofs, incr > 0 ? le : ls, incr);
      if (i > count)
	{
	  i = count;
	  count = 0;
	}
      else count -= i;
      dest = Interpolate(dest, v, &ofs, incr, i);
      if (ofs>=le)
	{
	  /* fold the overshoot back in */
	  ofs = le2 - ofs;
	  incr *= -1;
	}
      else if (ofs <= ls)
	{
	  ofs = ls2 - ofs;
	  incr *= -1;
	}
    }

  vp->sample_increment=incr;
  vp->sample_offset=ofs; /* Update offset */
  return song->resample_buffer;
}

/*********************** vibrato versions ***************************/

/* We only need to compute one half of the vibrato sine cycle */
static int vib_phase_to_inc_ptr(int phase)
{
  if (phase < VIBRATO_SAMPLE_INCREMENTS/2)
    return VIBRATO_SAMPLE_INCREMENTS/2-1-phase;
  else if (phase >= 3*VIBRATO_SAMPLE_INCREMENTS/2)
    return 5*VIBRATO_SAMPLE_INCREMENTS/2-1-phase;
  else
    return phase-VIBRATO_SAMPLE_INCREMENTS/2;
}

static Sint32 update_vibrato(MidiSong *song, Voice *vp, int sign)
{
  Sint32 depth;
  int phase, pb;
  double a;

  if (vp->vibrato_phase++ >= 2*VIBRATO_SAMPLE_INCREMENTS-1)
    vp->vibrato_phase=0;
  phase=vib_phase_to_inc_ptr(vp->vibrato_phase);

  if (vp->vibrato_sample_increment[phase])
    {
      if (sign)
	return -vp->vibrato_sample_increment[phase];
      else
	return vp->vibrato_sample_increment[phase];
    }

  /* Need to compute this sample increment. */
  depth=vp->sample->vibrato_depth<<7;

  if (vp->vibrato_sweep)
    {
      /* Need to update sweep */
      vp->vibrato_sweep_position += vp->vibrato_sweep;
      if (vp->vibrato_sweep_position >= (1<<SWEEP_SHIFT))
	vp->vibrato_sweep=0;
      else
	{
	  /* Adjust depth */
	  depth *= vp->vibrato_sweep_position;
	  depth >>= SWEEP_SHIFT;
	}
    }

  a = TIM_FSCALE(((double)(vp->sample->sample_rate) *
		  (double)(vp->frequency)) /
		 ((double)(vp->sample->root_freq) *
		  (double)(song->rate)),
		 FRACTION_BITS);

  pb=(int)((timi_sine(vp->vibrato_phase *
		 (SINE_CYCLE_LENGTH/(2*VIBRATO_SAMPLE_INCREMENTS)))
	    * (double)(depth) * VIBRATO_AMPLITUDE_TUNING));

  if (pb<0)
    {
      pb=-pb;
      a /= bend_fine[(pb>>5) & 0xFF] * bend_coarse[pb>>13];
    }
  else
    a *= bend_fine[(pb>>5) & 0xFF] * bend_coarse[pb>>13];

  /* If the sweep's over, we can store the newly computed sample_increment */
  if (!vp->vibrato_sweep)
    vp->vibrato_sample_increment[phase]=(Sint32) a;

  if (sign)
    a = -a; /* need to preserve the loop direction */

  return (Sint32) a;
}

static sample_t *rs_vib_plain(MidiSong *song, int v, Sint32 *countptr)
{
  /* Play sample until end, then free the voice. */

  Voice *vp=&(song->voice[v]);
  sample_t
    *dest=song->resample_buffer;
  Sint32
    le=vp->sample->data_length,
    ofs=vp->sample_offset,
    incr=vp->sample_increment,
    count=*countptr;
  int
    cc=vp->vibrato_control_counter;

  /* This has never been tested */

  if (incr<0) incr = -incr; /* In case we're coming out of a bidir loop */

  while (count--)
    {
      if (!cc--)
	{
	  cc=vp->vibrato_control_ratio;
	  incr=update_vibrato(song, vp, 0);
	}
      dest = Interpolate(dest, v, &ofs, incr, 1);
      if (ofs >= le)
	{
	  if (ofs == le)
	    *dest++ = DataSample(v, (ofs>>FRACTION_BITS)-1)/2;
	  vp->status=VOICE_FREE;
	  *countptr-=count+1;
	  break;
	}
    }

  vp->vibrato_control_counter=cc;
  vp->sample_increment=incr;
  vp->sample_offset=ofs; /* Update offset */
  return song->resample_buffer;
}

static sample_t *rs_vib_loop(MidiSong *song, int v, Voice *vp, Sint32 count)
{
  /* Play sample until end-of-loop, skip back and continue. */

  Sint32
    ofs=vp->sample_offset,
    incr=vp->sample_increment,
    le=vp->sample->loop_end,
    ll=le - vp->sample->loop_start;
  sample_t
    *dest=song->resample_buffer;
  int
    cc=vp->vibrato_control_counter;
  Sint32 i;
  int
    vibflag=0;

  while (count)
    {
      /* Hopefully the loop is longer than an increment */
      while(ofs >= le)
	ofs -= ll;
      /* Precalc how many times to go through the loop, taking
	 the vibrato control ratio into account this time. */
      i = PRECALC_LOOP_COUNT(ofs, le, incr);
      if(i > count) i = count;
      if(i > cc)
	{
	  i = cc;
	  vibflag = 1;
	}
      else cc -= i;
      count -= i;
      dest = Interpolate(dest, v, &ofs, incr, i);
      if(vibflag)
	{
	  cc = vp->vibrato_control_ratio;
	  incr = update_vibrato(song, vp, 0);
	  vibflag = 0;
	}
    }

  vp->vibrato_control_counter=cc;
  vp->sample_increment=incr;
  vp->sample_offset=ofs; /* Update offset */
  return song->resample_buffer;
}

static sample_t *rs_vib_bidir(MidiSong *song, int v, Voice *vp, Sint32 count)
{
  Sint32
    ofs=vp->sample_offset,
    incr=vp->sample_increment,
    le=vp->sample->loop_end,
    ls=vp->sample->loop_start;
  sample_t
    *dest=song->resample_buffer;
  int
    cc=vp->vibrato_control_counter;
  Sint32
    le2=le<<1,
    ls2=ls<<1,
    i;
  int
    vibflag = 0;

  /* Play normally until inside the loop region */
  while (count && incr > 0 && ofs < ls)
    {
      i = PRECALC_LOOP_COUNT(ofs, ls, incr);
      if (i > count) i = count;
      if (i > cc)
	{
	  i = cc;
	  vibflag = 1;
	}
      else cc -= i;
      count -= i;
      dest = Interpolate(dest, v, &ofs, incr, i);
      if (vibflag)
	{
	  cc = vp->vibrato_control_ratio;
	  incr = update_vibrato(song, vp, 0);
	  vibflag = 0;
	}
    }

  /* Then do the bidirectional looping */
  while (count)
    {
      /* Precalc how many times we should go through the loop */
      i = PRECALC_LOOP_COUNT(ofs, incr > 0 ? le : ls, incr);
      if(i > count) i = count;
      if(i > cc)
	{
	  i = cc;
	  vibflag = 1;
	}
      else cc -= i;
      count -= i;
      dest = Interpolate(dest, v, &ofs, incr, i);
      if (vibflag)
	{
	  cc = vp->vibrato_control_ratio;
	  incr = update_vibrato(song, vp, (incr < 0));
	  vibflag = 0;
	}
      if (ofs >= le)
	{
	  /* fold the overshoot back in */
	  ofs = le2 - ofs;
	  incr *= -1;
	}
      else if (ofs <= ls)
	{
	  ofs = ls2 - ofs;
	  incr *= -1;
	}
    }

  vp->vibrato_control_counter=cc;
  vp->sample_increment=incr;
  vp->sample_offset=ofs; /* Update offset */
  return song->resample_buffer;
}

sample_t *resample_voice(MidiSong *song, int v, Sint32 *countptr)
{
  Sint32 ofs;
  Uint8 modes;
  Voice *vp=&(song->voice[v]);

  if (!(vp->sample->sample_rate))
    {
      /* Pre-resampled data -- just update the offset and check if
	 we're out of data. */
      sample_t *dest = song->resample_buffer;
      Sint32 n;

      ofs=vp->sample_offset >> FRACTION_BITS; /* Kind of silly to use
						 FRACTION_BITS here... */
      if (*countptr >= (vp->sample->data_length>>FRACTION_BITS) - ofs)
	{
	  /* Note finished. Free the voice. */
	  vp->status = VOICE_FREE;

	  /* Let the caller know how much data we had left */
	  *countptr = (vp->sample->data_length>>FRACTION_BITS) - ofs;
	}
      else
	vp->sample_offset += *countptr << FRACTION_BITS;

      /* Copied from the data in pieces */
      for (n = *countptr; n > 0; )
	{
	  const Sint32 part = n < WINDOW - 16 ? n : WINDOW - 16;
	  const sample_t *src = Window(v, ofs, ofs + part);
	  memcpy(dest, src + ofs, (size_t)part * sizeof(sample_t));
	  dest += part;
	  ofs += part;
	  n -= part;
	}
      return song->resample_buffer;
    }

  /* Need to resample. Use the proper function. */
  modes=vp->sample->modes;

  if (vp->vibrato_control_ratio)
    {
      if ((modes & MODES_LOOPING) &&
	  ((modes & MODES_ENVELOPE) ||
	   (vp->status==VOICE_ON || vp->status==VOICE_SUSTAINED)))
	{
	  if (modes & MODES_PINGPONG)
	    return rs_vib_bidir(song, v, vp, *countptr);
	  else
	    return rs_vib_loop(song, v, vp, *countptr);
	}
      else
	return rs_vib_plain(song, v, countptr);
    }
  else
    {
      if ((modes & MODES_LOOPING) &&
	  ((modes & MODES_ENVELOPE) ||
	   (vp->status==VOICE_ON || vp->status==VOICE_SUSTAINED)))
	{
	  if (modes & MODES_PINGPONG)
	    return rs_bidir(song, v, vp, *countptr);
	  else
	    return rs_loop(song, v, vp, *countptr);
	}
      else
	return rs_plain(song, v, countptr);
    }
}

/******************************* playmidi.c *******************************/

static void adjust_amplification(MidiSong *song)
{
  song->master_volume = (float)(song->amplification) / 100.0f;
}

static void reset_voices(MidiSong *song)
{
  int i;
  for (i=0; i<MAX_VOICES; i++)
    song->voice[i].status=VOICE_FREE;
}

/* Process the Reset All Controllers event */
static void reset_controllers(MidiSong *song, int c)
{
  song->channel[c].volume=90; /* Some standard says, although the SCC docs say 0. */
  song->channel[c].expression=127; /* SCC-1 does this. */
  song->channel[c].sustain=0;
  song->channel[c].pitchbend=0x2000;
  song->channel[c].pitchfactor=0; /* to be computed */
}

static void reset_midi(MidiSong *song)
{
  int i;
  for (i=0; i<MAXCHAN; i++)
    {
      reset_controllers(song, i);
      /* The rest of these are unaffected by the Reset All Controllers event */
      song->channel[i].program=song->default_program;
      song->channel[i].panning=NO_PANNING;
      song->channel[i].pitchsens=2;
      song->channel[i].bank=0; /* tone bank or drum set */
    }
  reset_voices(song);
}

/* The instrument's samples are read a few at a time */
static void select_sample(MidiSong *song, int v, Uint32 ip, int s)
{
  Sint32 f, cdiff, diff;
  int i, first, n;
  const PS3Midi_Sample *sp;
  PS3Midi_Sample closest;

  if (s==1)
    {
      UseSample(v, GetSamples(ip, 0, 1));
      return;
    }

  f=song->voice[v].orig_frequency;
  for (first=0; first<s; first+=n)
    {
      n = (s - first < INSTRUMENT_CHUNK) ? s - first : INSTRUMENT_CHUNK;
      sp = GetSamples(ip, first, n);
      for (i=0; i<n; i++, sp++)
	{
	  if (sp->low_freq <= f && sp->high_freq >= f)
	    {
	      UseSample(v, sp);
	      return;
	    }
	}
    }

  /*
     No suitable sample found! We'll select the sample whose root
     frequency is closest to the one we want. (Actually we should
     probably convert the low, high, and root frequencies to MIDI
     note values and compare those.)
   */
  cdiff=0x7FFFFFFF;
  memset(&closest, 0, sizeof(closest));
  for (first=0; first<s; first+=n)
    {
      n = (s - first < INSTRUMENT_CHUNK) ? s - first : INSTRUMENT_CHUNK;
      sp = GetSamples(ip, first, n);
      if (first == 0)
	closest = *sp;
      for (i=0; i<n; i++, sp++)
	{
	  diff=sp->root_freq - f;
	  if (diff<0) diff=-diff;
	  if (diff<cdiff)
	    {
	      cdiff=diff;
	      closest=*sp;
	    }
	}
    }
  UseSample(v, &closest);
}

static void recompute_freq(MidiSong *song, int v)
{
  int
    sign=(song->voice[v].sample_increment < 0), /* for bidirectional loops */
    pb=song->channel[song->voice[v].channel].pitchbend;
  double a;

  if (!song->voice[v].sample->sample_rate)
    return;

  if (song->voice[v].vibrato_control_ratio)
    {
      /* This instrument has vibrato. Invalidate any precomputed
         sample_increments. */

      int i=VIBRATO_SAMPLE_INCREMENTS;
      while (i--)
	song->voice[v].vibrato_sample_increment[i]=0;
    }

  if (pb==0x2000 || pb<0 || pb>0x3FFF)
    song->voice[v].frequency = song->voice[v].orig_frequency;
  else
    {
      pb-=0x2000;
      if (!(song->channel[song->voice[v].channel].pitchfactor))
	{
	  /* Damn. Somebody bent the pitch. */
	  Sint32 i=pb*song->channel[song->voice[v].channel].pitchsens;
	  if (pb<0)
	    i=-i;
	  song->channel[song->voice[v].channel].pitchfactor=
	    (float)(bend_fine[(i>>5) & 0xFF] * bend_coarse[i>>13]);
	}
      if (pb>0)
	song->voice[v].frequency=
	  (Sint32)(song->channel[song->voice[v].channel].pitchfactor *
		  (double)(song->voice[v].orig_frequency));
      else
	song->voice[v].frequency=
	  (Sint32)((double)(song->voice[v].orig_frequency) /
		  song->channel[song->voice[v].channel].pitchfactor);
    }

  a = TIM_FSCALE(((double)(song->voice[v].sample->sample_rate) *
		  (double)(song->voice[v].frequency)) /
		 ((double)(song->voice[v].sample->root_freq) *
		  (double)(song->rate)),
		 FRACTION_BITS);

  if (sign)
    a = -a; /* need to preserve the loop direction */

  song->voice[v].sample_increment = (Sint32)(a);
}

static void recompute_amp(MidiSong *song, int v)
{
  Sint32 tempamp;

  /* TODO: use fscale */

  tempamp= (song->voice[v].velocity *
	    song->channel[song->voice[v].channel].volume *
	    song->channel[song->voice[v].channel].expression); /* 21 bits */

  if (!(song->encoding & PE_MONO))
    {
      if (song->voice[v].panning > 60 && song->voice[v].panning < 68)
	{
	  song->voice[v].panned=PANNED_CENTER;

	  song->voice[v].left_amp=
	    TIM_FSCALENEG((double)(tempamp) * song->voice[v].sample->volume * song->master_volume,
			  21);
	}
      else if (song->voice[v].panning<5)
	{
	  song->voice[v].panned = PANNED_LEFT;

	  song->voice[v].left_amp=
	    TIM_FSCALENEG((double)(tempamp) * song->voice[v].sample->volume * song->master_volume,
			  20);
	}
      else if (song->voice[v].panning>123)
	{
	  song->voice[v].panned = PANNED_RIGHT;

	  song->voice[v].left_amp= /* left_amp will be used */
	    TIM_FSCALENEG((double)(tempamp) * song->voice[v].sample->volume * song->master_volume,
			  20);
	}
      else
	{
	  song->voice[v].panned = PANNED_MYSTERY;

	  song->voice[v].left_amp=
	    TIM_FSCALENEG((double)(tempamp) * song->voice[v].sample->volume * song->master_volume,
			  27);
	  song->voice[v].right_amp = song->voice[v].left_amp * (song->voice[v].panning);
	  song->voice[v].left_amp *= (float)(127 - song->voice[v].panning);
	}
    }
  else
    {
      song->voice[v].panned = PANNED_CENTER;

      song->voice[v].left_amp=
	TIM_FSCALENEG((double)(tempamp) * song->voice[v].sample->volume * song->master_volume,
		      21);
    }
}

/* The instruments are found in main memory */
static void start_note(MidiSong *song, const MidiEvent *e, int i)
{
  Uint32 ip;
  int j, samples;

  if (ISDRUMCHANNEL(song, e->channel))
    {
      if (!(ip=GetInstrument(1, song->channel[e->channel].bank, e->a)))
	{
	  if (!(ip=GetInstrument(1, 0, e->a)))
	    return; /* No instrument? Then we can't play. */
	}
      if (InstrumentSamples(ip) < 1)
	return;

      /* drums are supposed to have only one sample */
      UseSample(i, GetSamples(ip, 0, 1));

      if (song->voice[i].sample->note_to_use) /* Do we have a fixed pitch? */
	song->voice[i].orig_frequency = freq_table[(int)(song->voice[i].sample->note_to_use)];
      else
	song->voice[i].orig_frequency = freq_table[e->a & 0x7F];
    }
  else
    {
      if (song->channel[e->channel].program == SPECIAL_PROGRAM)
	ip=control.default_instrument;
      else if (!(ip=GetInstrument(0, song->channel[e->channel].bank,
				  song->channel[e->channel].program)))
	{
	  if (!(ip=GetInstrument(0, 0, song->channel[e->channel].program)))
	    return; /* No instrument? Then we can't play. */
	}
      if (!ip || (samples=InstrumentSamples(ip)) < 1)
	return;

      j = GetSamples(ip, 0, 1)->note_to_use;
      if (j) /* Fixed-pitch instrument? */
	song->voice[i].orig_frequency = freq_table[j];
      else
	song->voice[i].orig_frequency = freq_table[e->a & 0x7F];
      select_sample(song, i, ip, samples);
    }

  song->voice[i].status = VOICE_ON;
  song->voice[i].channel = e->channel;
  song->voice[i].note = e->a;
  song->voice[i].velocity = e->b;
  song->voice[i].sample_offset = 0;
  song->voice[i].sample_increment = 0; /* make sure it isn't negative */

  song->voice[i].tremolo_phase = 0;
  song->voice[i].tremolo_phase_increment = song->voice[i].sample->tremolo_phase_increment;
  song->voice[i].tremolo_sweep = song->voice[i].sample->tremolo_sweep_increment;
  song->voice[i].tremolo_sweep_position = 0;

  song->voice[i].vibrato_sweep = song->voice[i].sample->vibrato_sweep_increment;
  song->voice[i].vibrato_sweep_position = 0;
  song->voice[i].vibrato_control_ratio = song->voice[i].sample->vibrato_control_ratio;
  song->voice[i].vibrato_control_counter = song->voice[i].vibrato_phase = 0;
  for (j=0; j<VIBRATO_SAMPLE_INCREMENTS; j++)
    song->voice[i].vibrato_sample_increment[j] = 0;

  if (song->channel[e->channel].panning != NO_PANNING)
    song->voice[i].panning = song->channel[e->channel].panning;
  else
    song->voice[i].panning = song->voice[i].sample->panning;

  recompute_freq(song, i);
  recompute_amp(song, i);
  if (song->voice[i].sample->modes & MODES_ENVELOPE)
    {
      /* Ramp up from 0 */
      song->voice[i].envelope_stage = 0;
      song->voice[i].envelope_volume = 0;
      song->voice[i].control_counter = 0;
      recompute_envelope(song, i);
      apply_envelope_to_amp(song, i);
    }
  else
    {
      song->voice[i].envelope_increment = 0;
      apply_envelope_to_amp(song, i);
    }
}

static void kill_note(MidiSong *song, int i)
{
  song->voice[i].status = VOICE_DIE;
}

/* Only one instance of a note can be playing on a single channel. */
static void note_on(MidiSong *song, const MidiEvent *e)
{
  int i = song->voices, lowest=-1;
  Sint32 lv=0x7FFFFFFF, v;

  while (i--)
    {
      if (song->voice[i].status == VOICE_FREE)
	lowest=i; /* Can't get a lower volume than silence */
      else if (song->voice[i].channel==e->channel &&
	       (song->voice[i].note==e->a || song->channel[song->voice[i].channel].mono))
	kill_note(song, i);
    }

  if (lowest != -1)
    {
      /* Found a free voice. */
      start_note(song,e,lowest);
      return;
    }

  /* Look for the decaying note with the lowest volume */
  i = song->voices;
  while (i--)
    {
      if ((song->voice[i].status != VOICE_ON) &&
	  (song->voice[i].status != VOICE_DIE))
	{
	  v = song->voice[i].left_mix;
	  if ((song->voice[i].panned == PANNED_MYSTERY)
	      && (song->voice[i].right_mix > v))
	    v = song->voice[i].right_mix;
	  if (v<lv)
	    {
	      lv=v;
	      lowest=i;
	    }
	}
    }

  if (lowest != -1)
    {
      /* This can still cause a click, but if we had a free voice to
	 spare for ramping down this note, we wouldn't need to kill it
	 in the first place... Still, this needs to be fixed. Perhaps
	 we could use a reserve of voices to play dying notes only. */

      song->cut_notes++;
      song->voice[lowest].status=VOICE_FREE;
      start_note(song,e,lowest);
    }
  else
    song->lost_notes++;
}

static void finish_note(MidiSong *song, int i)
{
  if (song->voice[i].sample->modes & MODES_ENVELOPE)
    {
      /* We need to get the envelope out of Sustain stage */
      song->voice[i].envelope_stage = 3;
      song->voice[i].status = VOICE_OFF;
      recompute_envelope(song, i);
      apply_envelope_to_amp(song, i);
    }
  else
    {
      /* Set status to OFF so resample_voice() will let this voice out
	 of its loop, if any. In any case, this voice dies when it
	 hits the end of its data (ofs>=data_length). */
      song->voice[i].status = VOICE_OFF;
    }
}

static void note_off(MidiSong *song, const MidiEvent *e)
{
  int i = song->voices;

  while (i--)
    if (song->voice[i].status == VOICE_ON &&
	song->voice[i].channel == e->channel &&
	song->voice[i].note == e->a)
      {
	if (song->channel[e->channel].sustain)
	  {
	    song->voice[i].status = VOICE_SUSTAINED;
	  }
	else
	  finish_note(song, i);
	return;
      }
}

/* Process the All Notes Off event */
static void all_notes_off(MidiSong *song, const MidiEvent *e)
{
  int i = song->voices;
  int c = e->channel;

  while (i--)
    if (song->voice[i].status == VOICE_ON &&
	song->voice[i].channel == c)
      {
	if (song->channel[c].sustain)
	  song->voice[i].status = VOICE_SUSTAINED;
	else
	  finish_note(song, i);
      }
}

/* Process the All Sounds Off event */
static void all_sounds_off(MidiSong *song, const MidiEvent *e)
{
  int i = song->voices;
  int c = e->channel;

  while (i--)
    if (song->voice[i].channel == c &&
	song->voice[i].status != VOICE_FREE &&
	song->voice[i].status != VOICE_DIE)
      {
	kill_note(song, i);
      }
}

static void adjust_pressure(MidiSong *song, const MidiEvent *e)
{
  int i = song->voices;

  while (i--)
    if (song->voice[i].status == VOICE_ON &&
	song->voice[i].channel == e->channel &&
	song->voice[i].note == e->a)
      {
	song->voice[i].velocity = e->b;
	recompute_amp(song, i);
	apply_envelope_to_amp(song, i);
	return;
      }
}

static void drop_sustain(MidiSong *song, const MidiEvent *e)
{
  int i = song->voices;
  int c = e->channel;

  while (i--)
    if (song->voice[i].status == VOICE_SUSTAINED && song->voice[i].channel == c)
      finish_note(song, i);
}

static void adjust_pitchbend(MidiSong *song, const MidiEvent *e)
{
  int c = e->channel;
  int i = song->voices;

  while (i--)
    if (song->voice[i].status != VOICE_FREE && song->voice[i].channel == c)
      {
	recompute_freq(song, i);
      }
}

static void adjust_volume(MidiSong *song, const MidiEvent *e)
{
  int c = e->channel;
  int i = song->voices;

  while (i--)
    if (song->voice[i].channel == c &&
	(song->voice[i].status==VOICE_ON || song->voice[i].status==VOICE_SUSTAINED))
      {
	recompute_amp(song, i);
	apply_envelope_to_amp(song, i);
      }
}

static void seek_forward(MidiSong *song, Sint32 until_time)
{
  reset_voices(song);
  while (Event(current_event)->time < until_time)
    {
      const MidiEvent e = *Event(current_event);

      switch(e.type)
	{
	  /* All notes stay off. Just handle the parameter changes. */

	case ME_PITCH_SENS:
	  song->channel[e.channel].pitchsens = e.a;
	  song->channel[e.channel].pitchfactor = 0;
	  break;

	case ME_PITCHWHEEL:
	  song->channel[e.channel].pitchbend = e.a + e.b * 128;
	  song->channel[e.channel].pitchfactor = 0;
	  break;

	case ME_MAINVOLUME:
	  song->channel[e.channel].volume = e.a;
	  break;

	case ME_PAN:
	  song->channel[e.channel].panning = e.a;
	  break;

	case ME_EXPRESSION:
	  song->channel[e.channel].expression = e.a;
	  break;

	case ME_PROGRAM:
	  if (ISDRUMCHANNEL(song, e.channel))
	    /* Change drum set */
	    song->channel[e.channel].bank = e.a;
	  else
	    song->channel[e.channel].program = e.a;
	  break;

	case ME_SUSTAIN:
	  song->channel[e.channel].sustain = e.a;
	  break;

	case ME_RESET_CONTROLLERS:
	  reset_controllers(song, e.channel);
	  break;

	case ME_TONE_BANK:
	  song->channel[e.channel].bank = e.a;
	  break;

	case ME_EOT:
	  song->current_sample = e.time;
	  return;
	}
      current_event++;
    }
  /*song->current_sample=song->current_event->time;*/
  if (current_event != 0)
    current_event--;
  song->current_sample=until_time;
}

static void skip_to(MidiSong *song, Sint32 until_time)
{
  if (song->current_sample > until_time)
    song->current_sample = 0;

  reset_midi(song);
  song->buffered_count = 0;
  current_event = 0;

  if (until_time)
    seek_forward(song, until_time);
}

static void do_compute_data(MidiSong *song, Sint32 count)
{
  int i;
  memset(song->buffer_pointer, 0,
	 (song->encoding & PE_MONO) ? (count * 4) : (count * 8));
  for (i = 0; i < song->voices; i++)
    {
      if(song->voice[i].status != VOICE_FREE)
	mix_voice(song, song->buffer_pointer, i, count);
    }
  song->current_sample += count;
  song->buffer_pointer += (song->encoding & PE_MONO) ? count : count*2;
}

static void set_volume(MidiSong *song, int volume)
{
  int i;
  if (volume > MAX_AMPLIFICATION)
    song->amplification = MAX_AMPLIFICATION;
  else
  if (volume < 0)
    song->amplification = 0;
  else
    song->amplification = volume;
  adjust_amplification(song);
  for (i = 0; i < song->voices; i++)
    if (song->voice[i].status != VOICE_FREE)
      {
	recompute_amp(song, i);
	apply_envelope_to_amp(song, i);
      }
}

/* As Timidity_PlaySome() for a block of the song's buffer size, which
   always starts at the start of its buffer; returns the frames made */
static Sint32 play_some(MidiSong *song, Sint32 samples)
{
  Sint32 start_sample, end_sample;

  if (!song->playing)
    return 0;

  song->buffer_pointer = song->common_buffer;
  start_sample = song->current_sample;
  end_sample = song->current_sample+samples;
  while ( song->current_sample < end_sample ) {
    /* Handle all events that should happen at this time */
    while (Event(current_event)->time <= song->current_sample) {
      const MidiEvent e = *Event(current_event);

      switch(e.type) {
	/* Effects affecting a single note */
	case ME_NOTEON:
	  if (!(e.b)) /* Velocity 0? */
	    note_off(song, &e);
	  else
	    note_on(song, &e);
	  break;

	case ME_NOTEOFF:
	  note_off(song, &e);
	  break;

	case ME_KEYPRESSURE:
	  adjust_pressure(song, &e);
	  break;

	/* Effects affecting a single channel */
	case ME_PITCH_SENS:
	  song->channel[e.channel].pitchsens = e.a;
	  song->channel[e.channel].pitchfactor = 0;
	  break;

	case ME_PITCHWHEEL:
	  song->channel[e.channel].pitchbend = e.a + e.b * 128;
	  song->channel[e.channel].pitchfactor = 0;
	  /* Adjust pitch for notes already playing */
	  adjust_pitchbend(song, &e);
	  break;

	case ME_MAINVOLUME:
	  song->channel[e.channel].volume = e.a;
	  adjust_volume(song, &e);
	  break;

	case ME_PAN:
	  song->channel[e.channel].panning = e.a;
	  break;

	case ME_EXPRESSION:
	  song->channel[e.channel].expression = e.a;
	  adjust_volume(song, &e);
	  break;

	case ME_PROGRAM:
	  if (ISDRUMCHANNEL(song, e.channel)) {
	    /* Change drum set */
	    song->channel[e.channel].bank = e.a;
	  }
	  else
	    song->channel[e.channel].program = e.a;
	  break;

	case ME_SUSTAIN:
	  song->channel[e.channel].sustain = e.a;
	  if (!e.a)
	    drop_sustain(song, &e);
	  break;

	case ME_RESET_CONTROLLERS:
	  reset_controllers(song, e.channel);
	  break;

	case ME_ALL_NOTES_OFF:
	  all_notes_off(song, &e);
	  break;

	case ME_ALL_SOUNDS_OFF:
	  all_sounds_off(song, &e);
	  break;

	case ME_TONE_BANK:
	  song->channel[e.channel].bank = e.a;
	  break;

	case ME_EOT:
	  song->playing = 0;
	  return song->current_sample - start_sample;
        }
      current_event++;
    }
    if (Event(current_event)->time > end_sample)
      do_compute_data(song, end_sample-song->current_sample);
    else
      do_compute_data(song, Event(current_event)->time-song->current_sample);
  }
  return samples;
}

/******************************** the task ********************************/

static void DoBlock(void)
{
    Sint32 made;
    uint32_t bytes;

    if (desc.flags & PS3MIDI_DESC_VOLUME) {
        set_volume(&song, desc.volume);
    }
    if (desc.flags & PS3MIDI_DESC_START) {
        song.playing = 1;
        adjust_amplification(&song);
        skip_to(&song, 0);
    }
    if (desc.flags & PS3MIDI_DESC_SEEK) {
        skip_to(&song, desc.seek);
    }

    made = play_some(&song, control.frames);
    if (made > 0) {
        write_out(mix_buffer, mix_buffer, made * ((song.encoding & PE_MONO) ? 1 : 2));
        bytes = ((uint32_t)made * (uint32_t)frame_bytes + 15) & ~15U;
        Put(mix_buffer, desc.out, bytes);
    }
    desc.made = (uint32_t)(made > 0 ? made : 0);
    desc.sample = song.current_sample;
    desc.playing = (uint32_t)song.playing;
}

/* As Timidity_LoadSong() sets the song up */
static int SetUp(Uint8 *area, uint32_t area_size)
{
    const int channels = (control.encoding & PE_MONO) ? 1 : 2;
    uint32_t mix_size, resample_size, window_size, events_size, instrument_size, scratch_size;
    int i;

    switch (control.format) {
    case 0x8008: /* AUDIO_S8 */
        write_out = timi_s32tos8;
        break;
    case 0x0008: /* AUDIO_U8 */
        write_out = timi_s32tou8;
        break;
    case 0x8010: /* AUDIO_S16LSB */
        write_out = timi_s32tos16l;
        break;
    case 0x9010: /* AUDIO_S16MSB */
        write_out = timi_s32tos16b;
        break;
    case 0x0010: /* AUDIO_U16LSB */
        write_out = timi_s32tou16l;
        break;
    case 0x1010: /* AUDIO_U16MSB */
        write_out = timi_s32tou16b;
        break;
    case 0x8020: /* AUDIO_S32LSB */
        write_out = timi_s32tos32l;
        break;
    case 0x9020: /* AUDIO_S32MSB */
        write_out = timi_s32tos32b;
        break;
    case 0x9120: /* AUDIO_F32SYS */
        write_out = timi_s32tof32;
        break;
    default:
        return 0;
    }
    frame_bytes = (int)((control.format & 0xFF) / 8) * channels;

    mix_size = ((uint32_t)control.frames * 2 * sizeof(Sint32) + 127) & ~127U;
    resample_size = (((uint32_t)control.frames + 16) * sizeof(sample_t) + 127) & ~127U;
    window_size = (WINDOW * sizeof(sample_t) + 32 + 127) & ~127U;
    events_size = (EVENT_WINDOW * sizeof(MidiEvent) + 32 + 127) & ~127U;
    instrument_size = (INSTRUMENT_CHUNK * sizeof(PS3Midi_Sample) + 32 + 127) & ~127U;
    scratch_size = 128;
    done.ls_needed = mix_size + resample_size + window_size + events_size + instrument_size + scratch_size;
    done.ls_free = area_size;
    if (done.ls_needed > area_size || control.frames < 1 || control.frames > PS3MIDI_MAX_FRAMES ||
        control.voices < 1 || control.voices > MAX_VOICES || control.event_count < 1) {
        return 0;
    }
    mix_buffer = (Sint32 *)area;
    area += mix_size;
    resample_buffer = (sample_t *)area;
    area += resample_size;
    window_raw = area;
    area += window_size;
    events_raw = area;
    area += events_size;
    instrument_raw = area;
    area += instrument_size;
    scratch = area;

    memset(&song, 0, sizeof(song));
    song.rate = control.rate;
    song.encoding = control.encoding;
    song.amplification = DEFAULT_AMPLIFICATION;
    song.voices = control.voices;
    song.drumchannels = control.drumchannels;
    song.default_program = control.default_program;
    song.buffer_size = control.frames;
    song.control_ratio = control.control_ratio;
    song.common_buffer = mix_buffer;
    song.buffer_pointer = mix_buffer;
    song.resample_buffer = resample_buffer;
    for (i = 0; i < MAX_VOICES; ++i) {
        song.voice[i].sample = &voice_sample[i];
    }
    adjust_amplification(&song);
    reset_midi(&song);
    return 1;
}

int cellSpursTaskMain(qword argTask, uint64_t argTaskset)
{
    const uint64_t control_ea = spu_extract((vec_ullong2)argTask, 0);
    const uint64_t done_ea = spu_extract((vec_ullong2)argTask, 1);
    void *volatile_area;
    uint32_t volatile_size;
    Uint8 *area;
    uint32_t area_size;

    (void)argTaskset;
    if (cellSpursGetTaskVolatileArea(&volatile_area, &volatile_size) != CELL_OK) {
        return 1;
    }
    area = (Uint8 *)(((uintptr_t)volatile_area + 127) & ~(uintptr_t)127);
    area_size = volatile_size - (uint32_t)(area - (Uint8 *)volatile_area);

    for (;;) {
        cellSpursWaitSignal();
        Get(&control, control_ea, sizeof(control));
        if (control.quit) {
            break;
        }

        if (done.status != PS3MIDI_STATUS_READY) {
            done.status = SetUp(area, area_size) ? PS3MIDI_STATUS_READY : PS3MIDI_STATUS_NO_ROOM;
            if (done.status != PS3MIDI_STATUS_READY) {
                Put(&done, done_ea, sizeof(done));
                continue;
            }
        }

        while (done.done != control.submitted) {
            const uint64_t desc_ea = control.ring + (done.done % PS3MIDI_RING) * sizeof(PS3Midi_Desc);

            /* The volatile area may have been used by another task */
            window_data = 0;
            event_count = 0;

            Get(&desc, desc_ea, sizeof(desc));
            DoBlock();
            Put(&desc, desc_ea, sizeof(desc));
            ++done.done;
            Put(&done, done_ea, sizeof(done));

            /* Give way to more important work, such as SDL's mixing */
            if (done.done != control.submitted &&
                (cellSpursTaskPoll() & CELL_SPURS_TASK_POLL_FOUND_WORKLOAD)) {
                cellSpursYield();
            }
            Get(&control, control_ea, sizeof(control));
        }
        Put(&done, done_ea, sizeof(done));
    }
    return 0;
}
