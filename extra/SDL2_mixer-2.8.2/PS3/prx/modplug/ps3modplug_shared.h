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

/* What modplug.sprx (ps3modplug.cpp) and its SPU mixer
   (spu/ps3modplug.spu.cpp) share. Both are big-endian with 32-bit
   pointers, so libmodplug's channels are laid out the same on both. */

#ifndef PS3MODPLUG_SHARED_H
#define PS3MODPLUG_SHARED_H

#include <stdint.h>

#define PS3MODPLUG_MAX_CHANNELS 128  /* MAX_CHANNELS */
#define PS3MODPLUG_MAX_FRAMES   512  /* MIXBUFFERSIZE */
#define PS3MODPLUG_MIX_BYTES    96   /* the start of MODCHANNEL, all the mixer changes */
#define PS3MODPLUG_STACK        (16 * 1024)

#define PS3MODPLUG_SPLINE_BYTES (4 * 1024 * 2)        /* CzCUBICSPLINE::lut */
#define PS3MODPLUG_FIR_BYTES    (((2 << 10) + 1) * 8 * 2) /* CzWINDOWEDFIR::lut */

#define PS3MODPLUG_STATUS_STARTING 0
#define PS3MODPLUG_STATUS_READY    1

/* A channel to be mixed: the start of its MODCHANNEL and what else the
   mixer reads */
typedef struct PS3ModPlug_Channel
{
    uint8_t mix[PS3MODPLUG_MIX_BYTES];
    int32_t new_right_vol;   /* nNewRightVol */
    int32_t new_left_vol;    /* nNewLeftVol */
    int32_t fade_out_vol;    /* nFadeOutVol */
    uint32_t readable_start; /* where the sample's memory is */
    uint32_t readable_end;
    uint32_t pad[3];
} PS3ModPlug_Channel;

/* What to mix; the PPU writes it */
typedef struct PS3ModPlug_Control
{
    uint32_t submitted;      /* jobs asked for */
    uint32_t quit;
    uint32_t channels;       /* PS3ModPlug_Channel[count] */
    uint32_t count;          /* channels to mix (m_nMixChannels) */
    uint32_t frames;
    uint32_t sound_setup;    /* gdwSoundSetup */
    uint32_t max_mix_channels;
    int32_t dry_rofs;        /* gnDryROfsVol */
    int32_t dry_lofs;        /* gnDryLOfsVol */
    uint32_t mix;            /* int[2 * frames], the result */
    uint32_t spline;         /* the interpolation tables, from the PPU */
    uint32_t fir;
    uint32_t pad[20];
} PS3ModPlug_Control;

/* What the SPU did; the SPU writes it */
typedef struct PS3ModPlug_Done
{
    uint32_t done;           /* jobs done */
    uint32_t status;         /* PS3MODPLUG_STATUS_* */
    uint32_t used;           /* channels used, as CreateStereoMix() returns */
    int32_t dry_rofs;
    int32_t dry_lofs;
    uint32_t pad[27];
} PS3ModPlug_Done;

#define PS3MODPLUG_ASSERT(name, x) typedef int PS3ModPlug_assert_##name[(x) ? 1 : -1]
PS3MODPLUG_ASSERT(channel, sizeof(PS3ModPlug_Channel) == 128);
PS3MODPLUG_ASSERT(control, sizeof(PS3ModPlug_Control) == 128);
PS3MODPLUG_ASSERT(done, sizeof(PS3ModPlug_Done) == 128);

#endif /* PS3MODPLUG_SHARED_H */
