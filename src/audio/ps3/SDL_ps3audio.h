/*
  Simple DirectMedia Layer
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
#include "../../SDL_internal.h"

#ifndef SDL_ps3audio_h_
#define SDL_ps3audio_h_

#include "../SDL_sysaudio.h"

#include <sys/event.h>
#include <cell/audio.h>

/* Hidden "this" pointer for the audio functions */
#define _THIS SDL_AudioDevice *this

struct SDL_PrivateAudioData
{
    CellAudioPortConfig config;
    uint32_t port;
    SDL_bool port_open;
    SDL_bool port_started;
    SDL_bool audio_initialized;    /* we called cellAudioInit() and must call cellAudioQuit() */
    SDL_bool module_loaded;        /* we loaded CELL_SYSMODULE_AUDIO and must unload it */
    sys_event_queue_t queue;
    sys_ipc_key_t queue_key;
    SDL_bool queue_created;
    SDL_bool queue_set;
    Uint8 *mixbuf;                 /* one block, copied into the port ring in PlayDevice */

#ifdef SDL_AUDIO_DRIVER_PS3_MICROPHONE
    /* Capture, from the microphone the user chose in the system's settings */
    SDL_bool mic_module_loaded;    /* we loaded CELL_SYSMODULE_MIC and must unload it */
    SDL_bool mic_initialized;      /* we called cellMicInit() and must call cellMicEnd() */
    SDL_bool mic_open;
    SDL_bool mic_started;
    sys_event_queue_t mic_queue;   /* libmic's DATA and DETACH events */
    sys_ipc_key_t mic_queue_key;
    SDL_bool mic_queue_created;
    SDL_bool mic_queue_set;
#endif
};

/* Stops the SPU that mixes and resamples, if it was started */
extern void PS3AUDIO_QuitSPU(void);

#endif /* SDL_ps3audio_h_ */

/* vi: set ts=4 sw=4 expandtab: */
