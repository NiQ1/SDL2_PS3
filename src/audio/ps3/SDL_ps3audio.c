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
   writes the next block a little ahead of the hardware read position.

   With SDL_AUDIO_DRIVER_PS3_MICROPHONE, capture reads libmic's echo-cancelled
   stream from the active microphone (a USB or Bluetooth headset, or the
   PlayStation Eye), which the user chooses in the system's settings. */

#include "SDL_audio.h"
#include "SDL_timer.h"
#include "../SDL_audio_c.h"
#include "SDL_ps3audio.h"

#include <cell/sysmodule.h>
#ifdef SDL_AUDIO_DRIVER_PS3_MICROPHONE
#include <cell/mic.h>
#include <sys/timer.h>
#endif

#define PS3AUDIO_NUM_BLOCKS CELL_AUDIO_BLOCK_8

/* How many blocks ahead of the hardware read position new audio is written */
#define PS3AUDIO_LATENCY_BLOCKS 2

#ifdef SDL_AUDIO_DRIVER_PS3_MICROPHONE
/* libmic's active microphone, in its single device mode */
#define PS3AUDIO_MIC_DEVICE 0
/* How long to wait for the microphone to be reported after initializing,
   checking every few ms */
#define PS3AUDIO_MIC_ATTACH_WAIT    2000 /* ms */
#define PS3AUDIO_MIC_ATTACH_POLL_US 5000
/* How long to wait for an event before checking that the microphone is still
   there, and whether the device is being closed */
#define PS3AUDIO_MIC_EVENT_TIMEOUT_US 100000
#define PS3AUDIO_MIC_QUEUE_SIZE     32
#define PS3AUDIO_MIC_QUEUE_KEY      0x00005344344D4943ULL /* tried first; any free key works */
/* How much audio libmic keeps until it's read */
#define PS3AUDIO_MIC_BUFFER_MS      128
#endif

static Uint64 PS3AUDIO_GetReadIndex(_THIS)
{
    return *(volatile uint64_t *)(uintptr_t)this->hidden->config.readIndexAddr;
}

static void PS3AUDIO_CloseDevice(_THIS)
{
    struct SDL_PrivateAudioData *h = this->hidden;

#ifdef SDL_AUDIO_DRIVER_PS3_MICROPHONE
    if (h->mic_started) {
        cellMicStop(PS3AUDIO_MIC_DEVICE);
    }
    if (h->mic_open) {
        cellMicClose(PS3AUDIO_MIC_DEVICE);
    }
    if (h->mic_queue_set) {
        cellMicRemoveNotifyEventQueue(h->mic_queue_key);
    }
    if (h->mic_queue_created) {
        sys_event_queue_destroy(h->mic_queue, SYS_EVENT_QUEUE_DESTROY_FORCE);
    }
    if (h->mic_initialized) {
        cellMicEnd();
    }
    if (h->mic_module_loaded) {
        cellSysmoduleUnloadModule(CELL_SYSMODULE_MIC);
    }
#endif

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

#ifdef SDL_AUDIO_DRIVER_PS3_MICROPHONE
static int PS3AUDIO_OpenCaptureDevice(_THIS)
{
    struct SDL_PrivateAudioData *h = this->hidden;
    CellMicInputFormatI format;
    int ret, i;

    if (cellSysmoduleIsLoaded(CELL_SYSMODULE_MIC) != CELL_SYSMODULE_LOADED) {
        ret = cellSysmoduleLoadModule(CELL_SYSMODULE_MIC);
        if (ret != CELL_OK) {
            return SDL_SetError("cellSysmoduleLoadModule(CELL_SYSMODULE_MIC) failed: 0x%.8x", ret);
        }
        h->mic_module_loaded = SDL_TRUE;
    }

    ret = cellMicInit();
    if (ret == CELL_OK) {
        h->mic_initialized = SDL_TRUE;
    } else if (ret != (int)CELL_MICIN_ERROR_ALREADY_INIT) {
        return SDL_SetError("cellMicInit() failed: 0x%.8x", ret);
    }

    /* Right after libmic is initialized, the microphone is reported a moment
       later */
    for (i = 0; !cellMicIsAttached(PS3AUDIO_MIC_DEVICE); ++i) {
        if (!h->mic_initialized || i * PS3AUDIO_MIC_ATTACH_POLL_US >= PS3AUDIO_MIC_ATTACH_WAIT * 1000) {
            return SDL_SetError("No microphone is connected");
        }
        sys_timer_usleep(PS3AUDIO_MIC_ATTACH_POLL_US);
    }

    /* libmic sends an event when there's new audio, so the capture thread
       sleeps until then instead of polling */
    {
        sys_event_queue_attribute_t attr;
        sys_event_queue_attribute_initialize(attr);
        attr.attr_protocol = SYS_SYNC_FIFO;
        h->mic_queue_key = PS3AUDIO_MIC_QUEUE_KEY;
        for (i = 0; i < 64; ++i) {
            ret = sys_event_queue_create(&h->mic_queue, &attr, h->mic_queue_key, PS3AUDIO_MIC_QUEUE_SIZE);
            if (ret != EEXIST) {
                break;
            }
            h->mic_queue_key = PS3AUDIO_MIC_QUEUE_KEY + i + 1;
        }
        if (ret != CELL_OK) {
            return SDL_SetError("sys_event_queue_create() failed: 0x%.8x", ret);
        }
        h->mic_queue_created = SDL_TRUE;
    }
    ret = cellMicSetNotifyEventQueue(h->mic_queue_key);
    if (ret != CELL_OK) {
        return SDL_SetError("cellMicSetNotifyEventQueue() failed: 0x%.8x", ret);
    }
    h->mic_queue_set = SDL_TRUE;

    /* Only the echo-cancelled (DSP) stream is opened; it's resampled to the
       rate it's opened with */
    ret = cellMicOpenEx(PS3AUDIO_MIC_DEVICE, 48000, 1, 48000, PS3AUDIO_MIC_BUFFER_MS, CELLMIC_SIGTYPE_DSP);
    if (ret != CELL_OK) {
        return SDL_SetError("cellMicOpenEx() failed: 0x%.8x", ret);
    }
    h->mic_open = SDL_TRUE;

    ret = cellMicGetFormatDsp(PS3AUDIO_MIC_DEVICE, &format);
    if (ret != CELL_OK) {
        return SDL_SetError("cellMicGetFormatDsp() failed: 0x%.8x", ret);
    }
    if (format.bSubframeSize == 4) {
        this->spec.format = AUDIO_F32MSB;
    } else if (format.bSubframeSize == 2) {
        this->spec.format = format.bDataType ? AUDIO_S16MSB : AUDIO_S16LSB;
    } else {
        return SDL_SetError("Unsupported microphone format: %d bytes", (int)format.bSubframeSize);
    }
    this->spec.channels = format.bNrChannels;
    this->spec.freq = (int)format.uiSampRate;
    this->spec.samples = CELL_AUDIO_BLOCK_SAMPLES;
    SDL_CalculateAudioSpec(&this->spec);

    ret = cellMicStart(PS3AUDIO_MIC_DEVICE);
    if (ret != CELL_OK) {
        return SDL_SetError("cellMicStart() failed: 0x%.8x", ret);
    }
    h->mic_started = SDL_TRUE;
    return 0;
}
#endif /* SDL_AUDIO_DRIVER_PS3_MICROPHONE */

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

#ifdef SDL_AUDIO_DRIVER_PS3_MICROPHONE
    if (this->iscapture) {
        return PS3AUDIO_OpenCaptureDevice(this);
    }
#endif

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

#ifdef SDL_AUDIO_DRIVER_PS3_MICROPHONE
/* Waits for audio from the microphone. Returning 0 means it was disconnected,
   or the user switched to another one. */
static int PS3AUDIO_CaptureFromDevice(_THIS, void *buffer, int buflen)
{
    struct SDL_PrivateAudioData *h = this->hidden;

    for (;;) {
        sys_event_t event;
        int ret = cellMicReadDsp(PS3AUDIO_MIC_DEVICE, buffer, buflen);

        if (ret > 0) {
            return ret;
        } else if (ret < 0) {
            return 0;
        }

        /* Don't hold up closing the device */
        if (SDL_AtomicGet(&this->shutdown)) {
            SDL_memset(buffer, this->spec.silence, buflen);
            return buflen;
        }

        ret = sys_event_queue_receive(h->mic_queue, &event, PS3AUDIO_MIC_EVENT_TIMEOUT_US);
        if (ret == ETIMEDOUT) {
            /* A DETACH event may have been dropped by FlushCapture() */
            if (!cellMicIsAttached(PS3AUDIO_MIC_DEVICE)) {
                return 0;
            }
        } else if (ret != CELL_OK) {
            return 0;
        } else if (event.data1 == CELLMIC_DETACH && event.data2 == PS3AUDIO_MIC_DEVICE) {
            return 0;
        }
    }
}

static void PS3AUDIO_FlushCapture(_THIS)
{
    Uint8 buffer[1024];

    while (cellMicReadDsp(PS3AUDIO_MIC_DEVICE, buffer, sizeof(buffer)) > 0) {
    }
    /* Don't let the queue fill up while the device is paused */
    sys_event_queue_drain(this->hidden->mic_queue);
}
#endif /* SDL_AUDIO_DRIVER_PS3_MICROPHONE */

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
#ifdef SDL_AUDIO_DRIVER_PS3_MICROPHONE
    impl->CaptureFromDevice = PS3AUDIO_CaptureFromDevice;
    impl->FlushCapture = PS3AUDIO_FlushCapture;
    impl->HasCaptureSupport = SDL_TRUE;
    impl->OnlyHasDefaultCaptureDevice = SDL_TRUE;
#endif

    return SDL_TRUE; /* this audio target is available. */
}

AudioBootStrap PS3AUDIO_bootstrap = {
    "ps3", "PlayStation 3 libaudio", PS3AUDIO_Init, SDL_FALSE
};

#endif /* SDL_AUDIO_DRIVER_PS3 */

/* vi: set ts=4 sw=4 expandtab: */
