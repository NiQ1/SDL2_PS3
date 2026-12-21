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

#ifndef SDL_xbox360audio_h_
#define SDL_xbox360audio_h_

#include "../../core/windows/SDL_windows.h"
#include <xaudio2.h>
#ifdef SDL_AUDIO_DRIVER_XBOX360_MICROPHONE
#include <xhv2.h>
#include "../../SDL_dataqueue.h"
#endif

#include "../SDL_sysaudio.h"

/* Number of buffers cycled through the source voice. One is being filled by
   SDL while the others are queued in XAudio2. */
#define XBOX360_AUDIO_BUFFERS 3

struct SDL_PrivateAudioData
{
    IXAudio2 *ixa2;
    IXAudio2SourceVoice *source;
    IXAudio2MasteringVoice *mastering;
    SDL_sem *semaphore;
    Uint8 *mixbuf;
    int mixlen;
    int nextbuf;
#ifdef SDL_AUDIO_DRIVER_XBOX360_MICROPHONE
    PIXHV2ENGINE xhv;
    DWORD mic_user;      /* the controller whose headset is recorded */
    SDL_DataQueue *mic_queue;
    SDL_sem *mic_ready;  /* posted when there's new audio */
#endif
};

#endif /* SDL_xbox360audio_h_ */

/* vi: set ts=4 sw=4 expandtab: */
