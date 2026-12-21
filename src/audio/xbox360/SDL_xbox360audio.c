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

#ifdef SDL_AUDIO_DRIVER_XBOX360

/* Xbox 360 audio output through XAudio2.

   This is based on the XAudio2 backend SDL shipped until 2.0.6. A single
   source voice is fed from the SDL audio thread; XAudio2 signals a semaphore
   from its own thread every time a buffer finished playing. The mastering
   voice runs at the console's native format (48 kHz, 5.1), so the source
   voice keeps XAudio2's sample rate converter enabled and XAudio2 does the
   resampling and stereo to 5.1 mapping. PCM data is native (big-endian).

   With SDL_AUDIO_DRIVER_XBOX360_MICROPHONE, capture records the headset of
   the first controller that has one, through the voice library (XHV2),
   which hands over its raw microphone audio at 16 kHz. This is untested
   with a headset connected: only failing to open without one has been
   tried. */

#include "SDL_audio.h"
#include "SDL_timer.h"
#include "../SDL_audio_c.h"
#include "SDL_xbox360audio.h"

static void STDMETHODCALLTYPE VoiceCBOnBufferEnd(IXAudio2VoiceCallback *callback, void *data)
{
    /* Just signal the SDL audio thread and get out of XAudio2's way. */
    SDL_AudioDevice *device = (SDL_AudioDevice *)data;
    SDL_SemPost(device->hidden->semaphore);
}

static void STDMETHODCALLTYPE VoiceCBOnVoiceError(IXAudio2VoiceCallback *callback, void *data, HRESULT error)
{
    SDL_AudioDevice *device = (SDL_AudioDevice *)data;
    SDL_OpenedAudioDeviceDisconnected(device);
}

/* no-op callbacks... */
static void STDMETHODCALLTYPE VoiceCBOnStreamEnd(IXAudio2VoiceCallback *callback) {}
static void STDMETHODCALLTYPE VoiceCBOnVoiceProcessPassStart(IXAudio2VoiceCallback *callback, UINT32 bytes) {}
static void STDMETHODCALLTYPE VoiceCBOnVoiceProcessPassEnd(IXAudio2VoiceCallback *callback) {}
static void STDMETHODCALLTYPE VoiceCBOnBufferStart(IXAudio2VoiceCallback *callback, void *data) {}
static void STDMETHODCALLTYPE VoiceCBOnLoopEnd(IXAudio2VoiceCallback *callback, void *data) {}

static IXAudio2VoiceCallbackVtbl callbacks_vtable = {
    VoiceCBOnVoiceProcessPassStart,
    VoiceCBOnVoiceProcessPassEnd,
    VoiceCBOnStreamEnd,
    VoiceCBOnBufferStart,
    VoiceCBOnBufferEnd,
    VoiceCBOnLoopEnd,
    VoiceCBOnVoiceError
};

static IXAudio2VoiceCallback callbacks = { &callbacks_vtable };

#ifdef SDL_AUDIO_DRIVER_XBOX360_MICROPHONE
/* At most this much audio is kept for the capture thread */
#define XBOX360_MIC_QUEUE_BYTES (XHV_PCM_SAMPLE_RATE * XHV_PCM_BYTES_PER_SAMPLE / 2)
/* How long to wait for a headset to be reported after the voice library
   starts, and for audio before checking that the headset is still there */
#define XBOX360_MIC_ATTACH_WAIT 1000 /* ms */
#define XBOX360_MIC_DATA_WAIT   100  /* ms */

/* The voice library's callback has no user data; there's only one capture
   device, and the lock keeps it from going away during a callback */
static SDL_AudioDevice *XBOX360AUDIO_capture_device;
static SDL_SpinLock XBOX360AUDIO_capture_lock;

/* Called on the voice library's thread with each 20 ms of audio from each
   headset */
static VOID XBOX360AUDIO_MicrophoneData(DWORD user, PVOID data, DWORD size, PBOOL voice)
{
    SDL_AudioDevice *device;

    (void)voice;
    SDL_AtomicLock(&XBOX360AUDIO_capture_lock);
    device = XBOX360AUDIO_capture_device;
    if (device && user == device->hidden->mic_user) {
        /* If the game doesn't keep up, the oldest audio is dropped */
        if (SDL_CountDataQueue(device->hidden->mic_queue) + size > XBOX360_MIC_QUEUE_BYTES) {
            SDL_ClearDataQueue(device->hidden->mic_queue, XBOX360_MIC_QUEUE_BYTES);
        }
        SDL_WriteToDataQueue(device->hidden->mic_queue, data, size);
        SDL_SemPost(device->hidden->mic_ready);
    }
    SDL_AtomicUnlock(&XBOX360AUDIO_capture_lock);
}

static void XBOX360AUDIO_CloseCaptureDevice(SDL_AudioDevice *_this)
{
    struct SDL_PrivateAudioData *h = _this->hidden;

    SDL_AtomicLock(&XBOX360AUDIO_capture_lock);
    if (XBOX360AUDIO_capture_device == _this) {
        XBOX360AUDIO_capture_device = NULL;
    }
    SDL_AtomicUnlock(&XBOX360AUDIO_capture_lock);

    if (h->xhv) {
        IXHV2Engine_Release(h->xhv);
    }
    if (h->mic_queue) {
        SDL_FreeDataQueue(h->mic_queue);
    }
    if (h->mic_ready) {
        SDL_DestroySemaphore(h->mic_ready);
    }
}

static int XBOX360AUDIO_OpenCaptureDevice(SDL_AudioDevice *_this)
{
    struct SDL_PrivateAudioData *h = _this->hidden;
    /* Voice chat is the mode that records without playing the voice back
       in the headset; its encoded packets are left unread */
    XHV_PROCESSING_MODE modes[1] = { XHV_VOICECHAT_MODE };
    XHV_INIT_PARAMS params;
    HRESULT result;
    DWORD user;
    Uint32 start;

    h->mic_queue = SDL_NewDataQueue(XHV_PCM_SAMPLE_RATE * XHV_PCM_BYTES_PER_SAMPLE / 50, XBOX360_MIC_QUEUE_BYTES);
    h->mic_ready = SDL_CreateSemaphore(0);
    if (!h->mic_queue || !h->mic_ready) {
        return SDL_OutOfMemory();
    }

    /* The voice library needs XAudio2 with a mastering voice */
    result = IXAudio2_CreateMasteringVoice(h->ixa2, &h->mastering, XAUDIO2_DEFAULT_CHANNELS,
                                           XAUDIO2_DEFAULT_SAMPLERATE, 0, 0, NULL);
    if (result != S_OK) {
        return WIN_SetErrorFromHRESULT("XAudio2: Couldn't create mastering voice", result);
    }

    SDL_zero(params);
    params.dwMaxLocalTalkers = XHV_MAX_LOCAL_TALKERS;
    params.localTalkerEnabledModes = modes;
    params.dwNumLocalTalkerEnabledModes = SDL_arraysize(modes);
    params.pfnMicrophoneRawDataReady = XBOX360AUDIO_MicrophoneData;
    params.pXAudio2 = h->ixa2;
    result = XHV2CreateEngine(&params, NULL, &h->xhv);
    if (FAILED(result)) {
        h->xhv = NULL;
        return WIN_SetErrorFromHRESULT("XHV2CreateEngine() failed", result);
    }

    /* Headsets are reported a moment after the controllers are registered */
    for (user = 0; user < XHV_MAX_LOCAL_TALKERS; ++user) {
        IXHV2Engine_RegisterLocalTalker(h->xhv, user);
    }
    start = SDL_GetTicks();
    for (;;) {
        for (user = 0; user < XHV_MAX_LOCAL_TALKERS; ++user) {
            if (IXHV2Engine_IsHeadsetPresent(h->xhv, user)) {
                break;
            }
        }
        if (user < XHV_MAX_LOCAL_TALKERS) {
            break;
        }
        if (SDL_TICKS_PASSED(SDL_GetTicks(), start + XBOX360_MIC_ATTACH_WAIT)) {
            return SDL_SetError("No headset is connected");
        }
        SDL_Delay(20);
    }
    h->mic_user = user;
    for (user = 0; user < XHV_MAX_LOCAL_TALKERS; ++user) {
        if (user != h->mic_user) {
            IXHV2Engine_UnregisterLocalTalker(h->xhv, user);
        }
    }

    _this->spec.format = AUDIO_S16SYS;
    _this->spec.channels = 1;
    _this->spec.freq = XHV_PCM_SAMPLE_RATE;
    SDL_CalculateAudioSpec(&_this->spec);

    SDL_AtomicLock(&XBOX360AUDIO_capture_lock);
    XBOX360AUDIO_capture_device = _this;
    SDL_AtomicUnlock(&XBOX360AUDIO_capture_lock);

    result = IXHV2Engine_StartLocalProcessingModes(h->xhv, h->mic_user, modes, SDL_arraysize(modes));
    if (FAILED(result)) {
        return WIN_SetErrorFromHRESULT("XHV2: Couldn't start recording", result);
    }
    return 0;
}

/* Waits for audio from the headset. Returning 0 means it was unplugged. */
static int XBOX360AUDIO_CaptureFromDevice(SDL_AudioDevice *_this, void *buffer, int buflen)
{
    struct SDL_PrivateAudioData *h = _this->hidden;

    for (;;) {
        size_t got;

        SDL_AtomicLock(&XBOX360AUDIO_capture_lock);
        got = SDL_ReadFromDataQueue(h->mic_queue, buffer, buflen);
        SDL_AtomicUnlock(&XBOX360AUDIO_capture_lock);
        if (got > 0) {
            return (int)got;
        }

        /* Don't hold up closing the device */
        if (SDL_AtomicGet(&_this->shutdown)) {
            SDL_memset(buffer, _this->spec.silence, buflen);
            return buflen;
        }
        if (!IXHV2Engine_IsHeadsetPresent(h->xhv, h->mic_user)) {
            return 0;
        }
        SDL_SemWaitTimeout(h->mic_ready, XBOX360_MIC_DATA_WAIT);
    }
}

static void XBOX360AUDIO_FlushCapture(SDL_AudioDevice *_this)
{
    struct SDL_PrivateAudioData *h = _this->hidden;

    SDL_AtomicLock(&XBOX360AUDIO_capture_lock);
    SDL_ClearDataQueue(h->mic_queue, XBOX360_MIC_QUEUE_BYTES);
    SDL_AtomicUnlock(&XBOX360AUDIO_capture_lock);
    while (SDL_SemTryWait(h->mic_ready) == 0) {
    }
}
#endif /* SDL_AUDIO_DRIVER_XBOX360_MICROPHONE */

static void XBOX360AUDIO_ThreadInit(SDL_AudioDevice *_this)
{
    /* XAudio2 processes audio on hardware threads 4 and 5; keep the SDL
       mixing thread off the game's main thread (hardware thread 0). */
    XSetThreadProcessor(GetCurrentThread(), 5);
}

static Uint8 *XBOX360AUDIO_GetDeviceBuf(SDL_AudioDevice *_this)
{
    return _this->hidden->mixbuf + (_this->hidden->nextbuf * _this->hidden->mixlen);
}

static void XBOX360AUDIO_PlayDevice(SDL_AudioDevice *_this)
{
    XAUDIO2_BUFFER buffer;
    HRESULT result;

    if (!SDL_AtomicGet(&_this->enabled)) { /* shutting down? */
        return;
    }

    /* Submit the buffer that was just filled */
    SDL_zero(buffer);
    buffer.AudioBytes = _this->hidden->mixlen;
    buffer.pAudioData = XBOX360AUDIO_GetDeviceBuf(_this);
    buffer.pContext = _this;

    _this->hidden->nextbuf = (_this->hidden->nextbuf + 1) % XBOX360_AUDIO_BUFFERS;

    result = IXAudio2SourceVoice_SubmitSourceBuffer(_this->hidden->source, &buffer, NULL);
    if (result != S_OK) { /* uhoh, panic! */
        IXAudio2SourceVoice_FlushSourceBuffers(_this->hidden->source);
        SDL_OpenedAudioDeviceDisconnected(_this);
    }
}

static void XBOX360AUDIO_WaitDevice(SDL_AudioDevice *_this)
{
    if (SDL_AtomicGet(&_this->enabled)) {
        SDL_SemWait(_this->hidden->semaphore);
    }
}

static void XBOX360AUDIO_CloseDevice(SDL_AudioDevice *_this)
{
    IXAudio2 *ixa2 = _this->hidden->ixa2;
    IXAudio2SourceVoice *source = _this->hidden->source;
    IXAudio2MasteringVoice *mastering = _this->hidden->mastering;

#ifdef SDL_AUDIO_DRIVER_XBOX360_MICROPHONE
    if (_this->iscapture) {
        XBOX360AUDIO_CloseCaptureDevice(_this);
    }
#endif
    if (source) {
        IXAudio2SourceVoice_Stop(source, 0, XAUDIO2_COMMIT_NOW);
        IXAudio2SourceVoice_FlushSourceBuffers(source);
        IXAudio2SourceVoice_DestroyVoice(source);
    }
    if (ixa2) {
        IXAudio2_StopEngine(ixa2);
    }
    if (mastering) {
        IXAudio2MasteringVoice_DestroyVoice(mastering);
    }
    if (ixa2) {
        IXAudio2_Release(ixa2);
    }
    if (_this->hidden->semaphore) {
        SDL_DestroySemaphore(_this->hidden->semaphore);
    }
    SDL_free(_this->hidden->mixbuf);
    SDL_free(_this->hidden);
}

static int XBOX360AUDIO_OpenDevice(SDL_AudioDevice *_this, const char *devname)
{
    HRESULT result;
    WAVEFORMATEX waveformat;
    SDL_AudioFormat test_format;
    IXAudio2 *ixa2 = NULL;

    if (XAudio2Create(&ixa2, 0, XAUDIO2_DEFAULT_PROCESSOR) != S_OK) {
        return SDL_SetError("XAudio2: XAudio2Create() failed at open.");
    }

    /* Initialize all variables that we clean on shutdown */
    _this->hidden = (struct SDL_PrivateAudioData *)SDL_calloc(1, sizeof(*_this->hidden));
    if (!_this->hidden) {
        IXAudio2_Release(ixa2);
        return SDL_OutOfMemory();
    }
    _this->hidden->ixa2 = ixa2;

#ifdef SDL_AUDIO_DRIVER_XBOX360_MICROPHONE
    if (_this->iscapture) {
        return XBOX360AUDIO_OpenCaptureDevice(_this);
    }
#endif

    /* One buffer is always the one SDL is filling */
    _this->hidden->semaphore = SDL_CreateSemaphore(XBOX360_AUDIO_BUFFERS - 1);
    if (!_this->hidden->semaphore) {
        return SDL_SetError("XAudio2: CreateSemaphore() failed!");
    }

    for (test_format = SDL_FirstAudioFormat(_this->spec.format); test_format; test_format = SDL_NextAudioFormat()) {
        if (test_format == AUDIO_S16SYS || test_format == AUDIO_F32SYS) {
            break;
        }
    }
    if (!test_format) {
        /* Let SDL convert anything else */
        test_format = AUDIO_S16SYS;
    }
    _this->spec.format = test_format;

    /* Update the fragment size as size in bytes */
    SDL_CalculateAudioSpec(&_this->spec);

    _this->hidden->mixlen = _this->spec.size;
    _this->hidden->mixbuf = (Uint8 *)SDL_malloc(XBOX360_AUDIO_BUFFERS * _this->hidden->mixlen);
    if (!_this->hidden->mixbuf) {
        return SDL_OutOfMemory();
    }
    SDL_memset(_this->hidden->mixbuf, _this->spec.silence, XBOX360_AUDIO_BUFFERS * _this->hidden->mixlen);

    /* We feed a Source, it feeds the Mastering, which feeds the device. */
    result = IXAudio2_CreateMasteringVoice(ixa2, &_this->hidden->mastering,
                                           XAUDIO2_DEFAULT_CHANNELS,
                                           XAUDIO2_DEFAULT_SAMPLERATE, 0, 0, NULL);
    if (result != S_OK) {
        return WIN_SetErrorFromHRESULT("XAudio2: Couldn't create mastering voice", result);
    }

    SDL_zero(waveformat);
    if (SDL_AUDIO_ISFLOAT(_this->spec.format)) {
        waveformat.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
    } else {
        waveformat.wFormatTag = WAVE_FORMAT_PCM;
    }
    waveformat.wBitsPerSample = SDL_AUDIO_BITSIZE(_this->spec.format);
    waveformat.nChannels = _this->spec.channels;
    waveformat.nSamplesPerSec = _this->spec.freq;
    waveformat.nBlockAlign = waveformat.nChannels * (waveformat.wBitsPerSample / 8);
    waveformat.nAvgBytesPerSec = waveformat.nSamplesPerSec * waveformat.nBlockAlign;
    waveformat.cbSize = 0;

    result = IXAudio2_CreateSourceVoice(ixa2, &_this->hidden->source, &waveformat,
                                        XAUDIO2_VOICE_NOPITCH,
                                        1.0f, &callbacks, NULL, NULL);
    if (result != S_OK) {
        return WIN_SetErrorFromHRESULT("XAudio2: Couldn't create source voice", result);
    }

    /* Start everything playing! */
    result = IXAudio2_StartEngine(ixa2);
    if (result != S_OK) {
        return WIN_SetErrorFromHRESULT("XAudio2: Couldn't start engine", result);
    }

    result = IXAudio2SourceVoice_Start(_this->hidden->source, 0, XAUDIO2_COMMIT_NOW);
    if (result != S_OK) {
        return WIN_SetErrorFromHRESULT("XAudio2: Couldn't start source voice", result);
    }

    return 0; /* good to go. */
}

static SDL_bool XBOX360AUDIO_Init(SDL_AudioDriverImpl *impl)
{
    /* Set the function pointers */
    impl->OpenDevice = XBOX360AUDIO_OpenDevice;
    impl->ThreadInit = XBOX360AUDIO_ThreadInit;
    impl->PlayDevice = XBOX360AUDIO_PlayDevice;
    impl->WaitDevice = XBOX360AUDIO_WaitDevice;
    impl->GetDeviceBuf = XBOX360AUDIO_GetDeviceBuf;
    impl->CloseDevice = XBOX360AUDIO_CloseDevice;

    impl->OnlyHasDefaultOutputDevice = SDL_TRUE;
#ifdef SDL_AUDIO_DRIVER_XBOX360_MICROPHONE
    impl->CaptureFromDevice = XBOX360AUDIO_CaptureFromDevice;
    impl->FlushCapture = XBOX360AUDIO_FlushCapture;
    impl->HasCaptureSupport = SDL_TRUE;
    impl->OnlyHasDefaultCaptureDevice = SDL_TRUE;
#endif

    return SDL_TRUE; /* this audio target is available. */
}

AudioBootStrap XBOX360AUDIO_bootstrap = {
    "xaudio2", "Xbox 360 XAudio2", XBOX360AUDIO_Init, SDL_FALSE
};

#endif /* SDL_AUDIO_DRIVER_XBOX360 */

/* vi: set ts=4 sw=4 expandtab: */
