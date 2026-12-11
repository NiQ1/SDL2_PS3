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
   resampling and stereo to 5.1 mapping. PCM data is native (big-endian). */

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

    return SDL_TRUE; /* this audio target is available. */
}

AudioBootStrap XBOX360AUDIO_bootstrap = {
    "xaudio2", "Xbox 360 XAudio2", XBOX360AUDIO_Init, SDL_FALSE
};

#endif /* SDL_AUDIO_DRIVER_XBOX360 */

/* vi: set ts=4 sw=4 expandtab: */
