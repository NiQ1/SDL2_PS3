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

#ifdef SDL_AUDIO_DRIVER_PS3

/* Output audio through libaudio on the PS3.

   libaudio plays a ring of nBlock blocks of 256 stereo float samples at 48 kHz
   straight out of the port buffer, and posts an event to a notify queue every
   time it has consumed a block. The audio thread waits for that event, then
   writes the next block a little ahead of the hardware read position. */

#include "SDL_audio.h"
#include "SDL_timer.h"
#include "../SDL_audio_c.h"
#include "SDL_ps3audio.h"

#include <cell/sysmodule.h>

#define PS3AUDIO_NUM_BLOCKS CELL_AUDIO_BLOCK_8

/* How many blocks ahead of the hardware read position new audio is written */
#define PS3AUDIO_LATENCY_BLOCKS 2

static Uint64 PS3AUDIO_GetReadIndex(_THIS)
{
    return *(volatile uint64_t *)(uintptr_t)this->hidden->config.readIndexAddr;
}

static void PS3AUDIO_CloseDevice(_THIS)
{
    struct SDL_PrivateAudioData *h = this->hidden;

    if (h->port_started) {
        cellAudioPortStop(h->port);
    }
    if (h->queue_set) {
        cellAudioRemoveNotifyEventQueue(h->queue_key);
    }
    if (h->port_open) {
        cellAudioPortClose(h->port);
    }
    if (h->queue_created) {
        sys_event_queue_destroy(h->queue, 0);
    }
    if (h->audio_initialized) {
        cellAudioQuit();
    }
    if (h->module_loaded) {
        cellSysmoduleUnloadModule(CELL_SYSMODULE_AUDIO);
    }
    SDL_free(h->mixbuf);
    SDL_free(h);
    this->hidden = NULL;
}

static int PS3AUDIO_OpenDevice(_THIS, const char *devname)
{
    struct SDL_PrivateAudioData *h;
    CellAudioPortParam params;
    int ret;

    h = (struct SDL_PrivateAudioData *)SDL_calloc(1, sizeof(*h));
    if (!h) {
        return SDL_OutOfMemory();
    }
    this->hidden = h;

    if (cellSysmoduleIsLoaded(CELL_SYSMODULE_AUDIO) != CELL_SYSMODULE_LOADED) {
        ret = cellSysmoduleLoadModule(CELL_SYSMODULE_AUDIO);
        if (ret != CELL_OK) {
            return SDL_SetError("cellSysmoduleLoadModule(CELL_SYSMODULE_AUDIO) failed: 0x%.8x", ret);
        }
        h->module_loaded = SDL_TRUE;
    }

    ret = cellAudioInit();
    if (ret == CELL_OK) {
        h->audio_initialized = SDL_TRUE;
    } else if (ret != (int)CELL_AUDIO_ERROR_ALREADY_INIT) {
        return SDL_SetError("cellAudioInit() failed: 0x%.8x", ret);
    }

    /* The hardware only takes big endian float samples, stereo or 8 channels,
       at 48 kHz, in blocks of 256 samples. SDL converts everything else. */
    this->spec.format = AUDIO_F32MSB;
    this->spec.freq = 48000;
    this->spec.channels = 2;
    this->spec.samples = CELL_AUDIO_BLOCK_SAMPLES;
    SDL_CalculateAudioSpec(&this->spec);

    SDL_zero(params);
    params.nChannel = CELL_AUDIO_PORT_2CH;
    params.nBlock = PS3AUDIO_NUM_BLOCKS;
    params.attr = 0;
    params.level = 1.0f;
    ret = cellAudioPortOpen(&params, &h->port);
    if (ret != CELL_OK) {
        return SDL_SetError("cellAudioPortOpen() failed: 0x%.8x", ret);
    }
    h->port_open = SDL_TRUE;

    ret = cellAudioGetPortConfig(h->port, &h->config);
    if (ret != CELL_OK) {
        return SDL_SetError("cellAudioGetPortConfig() failed: 0x%.8x", ret);
    }
    if (h->config.portSize != (Uint32)this->spec.size * h->config.nBlock) {
        return SDL_SetError("Unexpected audio port size %u", (unsigned int)h->config.portSize);
    }

    /* Start from silence */
    SDL_memset((void *)(uintptr_t)h->config.portAddr, 0, h->config.portSize);

    h->mixbuf = (Uint8 *)SDL_malloc(this->spec.size);
    if (!h->mixbuf) {
        return SDL_OutOfMemory();
    }
    SDL_memset(h->mixbuf, 0, this->spec.size);

    /* An event is sent to this queue every time a block has been played */
    ret = cellAudioCreateNotifyEventQueue(&h->queue, &h->queue_key);
    if (ret != CELL_OK) {
        return SDL_SetError("cellAudioCreateNotifyEventQueue() failed: 0x%.8x", ret);
    }
    h->queue_created = SDL_TRUE;

    ret = cellAudioSetNotifyEventQueue(h->queue_key);
    if (ret != CELL_OK) {
        return SDL_SetError("cellAudioSetNotifyEventQueue() failed: 0x%.8x", ret);
    }
    h->queue_set = SDL_TRUE;
    sys_event_queue_drain(h->queue);

    ret = cellAudioPortStart(h->port);
    if (ret != CELL_OK) {
        return SDL_SetError("cellAudioPortStart() failed: 0x%.8x", ret);
    }
    h->port_started = SDL_TRUE;

    return 0;
}

static void PS3AUDIO_WaitDevice(_THIS)
{
    sys_event_t event;

    /* Wait for the hardware to finish a block (5.3 ms); time out generously
       so the audio thread can't hang if the port stops. */
    sys_event_queue_receive(this->hidden->queue, &event, 100 * 1000);
}

static Uint8 *PS3AUDIO_GetDeviceBuf(_THIS)
{
    return this->hidden->mixbuf;
}

static void PS3AUDIO_PlayDevice(_THIS)
{
    struct SDL_PrivateAudioData *h = this->hidden;
    const Uint64 nblocks = h->config.nBlock;
    const Uint64 block = (PS3AUDIO_GetReadIndex(this) + PS3AUDIO_LATENCY_BLOCKS) % nblocks;
    Uint8 *dst = (Uint8 *)(uintptr_t)h->config.portAddr + (size_t)block * this->spec.size;

    SDL_memcpy(dst, h->mixbuf, this->spec.size);
}

static void PS3AUDIO_Deinitialize(void)
{
#ifdef SDL_AUDIO_PLATFORM_ACCELERATION
    PS3AUDIO_QuitSPU();
#endif
}

static SDL_bool PS3AUDIO_Init(SDL_AudioDriverImpl *impl)
{
    impl->OpenDevice = PS3AUDIO_OpenDevice;
    impl->PlayDevice = PS3AUDIO_PlayDevice;
    impl->WaitDevice = PS3AUDIO_WaitDevice;
    impl->GetDeviceBuf = PS3AUDIO_GetDeviceBuf;
    impl->CloseDevice = PS3AUDIO_CloseDevice;
    impl->Deinitialize = PS3AUDIO_Deinitialize;
    impl->OnlyHasDefaultOutputDevice = SDL_TRUE;

    return SDL_TRUE; /* this audio target is available. */
}

AudioBootStrap PS3AUDIO_bootstrap = {
    "ps3", "PlayStation 3 libaudio", PS3AUDIO_Init, SDL_FALSE
};

#endif /* SDL_AUDIO_DRIVER_PS3 */

/* vi: set ts=4 sw=4 expandtab: */
