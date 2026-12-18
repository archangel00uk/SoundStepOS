#include "wasapi_renderer.h"

#include <windows.h>
#include <objbase.h>
#include <ksmedia.h>
#include <mmreg.h>

#include <cstdio>
#include <cstring>

namespace sso::audio {

namespace {

void LogHr(const char* stage, HRESULT hr) {
    std::fprintf(stderr, "[render] %s failed: 0x%08lX\n", stage,
                 static_cast<unsigned long>(hr));
}

} // namespace

WasapiRenderer::~WasapiRenderer() {
    Stop();
}

bool WasapiRenderer::Start(uint32_t sampleRate) {
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                  IID_PPV_ARGS(&enumerator_));
    if (FAILED(hr)) {
        LogHr("CoCreateInstance", hr);
        return false;
    }

    hr = enumerator_->GetDefaultAudioEndpoint(eRender, eMultimedia, &device_);
    if (FAILED(hr)) {
        LogHr("GetDefaultAudioEndpoint", hr);
        Stop();
        return false;
    }

    hr = device_->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                           reinterpret_cast<void**>(&client_));
    if (FAILED(hr)) {
        LogHr("Activate", hr);
        Stop();
        return false;
    }

    // Use the device's own mix format so the render stream always matches the
    // device (stereo, 5.1, 7.1, etc.). Our DSP output is stereo and is upmixed
    // to the device channel count in Write().
    WAVEFORMATEX* mix = nullptr;
    hr = client_->GetMixFormat(&mix);
    if (FAILED(hr) || !mix) {
        LogHr("GetMixFormat", hr);
        Stop();
        return false;
    }

    channels_ = mix->nChannels;
    if (mix->nSamplesPerSec != sampleRate) {
        std::fprintf(stderr, "[render] device rate %u != capture rate %u\n",
                     mix->nSamplesPerSec, sampleRate);
    }
    std::fprintf(stderr, "[render] mix format: %u Hz, %u ch\n", mix->nSamplesPerSec, channels_);

    // Prefer low-latency shared streaming (IAudioClient3) with the engine's
    // minimum period; fall back to classic event-driven Initialize.
    bool initialized = false;
    IAudioClient3* client3 = nullptr;
    if (SUCCEEDED(client_->QueryInterface(__uuidof(IAudioClient3),
                                          reinterpret_cast<void**>(&client3)))) {
        UINT32 defaultFrames = 0, minFrames = 0, baseFrames = 0, maxFrames = 0;
        if (SUCCEEDED(client3->GetSharedModeEnginePeriod(mix, &defaultFrames, &minFrames,
                                                         &baseFrames, &maxFrames))) {
            hr = client3->InitializeSharedAudioStream(AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                                      minFrames, mix, nullptr);
            initialized = SUCCEEDED(hr);
            if (FAILED(hr)) LogHr("InitializeSharedAudioStream", hr);
        }
        client3->Release();
    }

    if (!initialized) {
        const REFERENCE_TIME bufferDuration = 200000; // 20 ms fallback
        hr = client_->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                 AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                 bufferDuration, 0, mix, nullptr);
        if (FAILED(hr)) {
            LogHr("Initialize", hr);
            CoTaskMemFree(mix);
            Stop();
            return false;
        }
    }
    CoTaskMemFree(mix);

    hr = client_->GetService(__uuidof(IAudioRenderClient),
                             reinterpret_cast<void**>(&render_));
    if (FAILED(hr)) {
        LogHr("GetService", hr);
        Stop();
        return false;
    }

    hr = client_->GetBufferSize(&bufferFrames_);
    if (FAILED(hr)) {
        LogHr("GetBufferSize", hr);
        Stop();
        return false;
    }

    event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!event_) {
        Stop();
        return false;
    }

    hr = client_->SetEventHandle(event_);
    if (FAILED(hr)) {
        LogHr("SetEventHandle", hr);
        Stop();
        return false;
    }

    hr = client_->Start();
    if (FAILED(hr)) {
        LogHr("Start", hr);
        Stop();
        return false;
    }

    return true;
}

void WasapiRenderer::Stop() {
    if (client_) client_->Stop();
    if (event_) {
        CloseHandle(event_);
        event_ = nullptr;
    }
    if (render_) {
        render_->Release();
        render_ = nullptr;
    }
    if (client_) {
        client_->Release();
        client_ = nullptr;
    }
    if (device_) {
        device_->Release();
        device_ = nullptr;
    }
    if (enumerator_) {
        enumerator_->Release();
        enumerator_ = nullptr;
    }
    bufferFrames_ = 0;
}

bool WasapiRenderer::WaitForBuffer(DWORD timeoutMs, HANDLE stopEvent) {
    if (!event_) return false;
    if (!stopEvent) {
        return WaitForSingleObject(event_, timeoutMs) == WAIT_OBJECT_0;
    }
    HANDLE handles[2] = { event_, stopEvent };
    return WaitForMultipleObjects(2, handles, FALSE, timeoutMs) == WAIT_OBJECT_0;
}

UINT32 WasapiRenderer::GetPadding() {
    if (!client_) return 0;
    UINT32 padding = 0;
    if (FAILED(client_->GetCurrentPadding(&padding))) return 0;
    return padding;
}

UINT32 WasapiRenderer::Write(const float* src, UINT32 frames) {
    if (!render_) return 0;

    UINT32 padding = 0;
    if (FAILED(client_->GetCurrentPadding(&padding))) return 0;

    const UINT32 free = (padding < bufferFrames_) ? (bufferFrames_ - padding) : 0;
    if (free == 0) return 0;

    const UINT32 n = (frames < free) ? frames : free;

    float* dst = nullptr;
    if (FAILED(render_->GetBuffer(n, reinterpret_cast<BYTE**>(&dst))) || !dst) return 0;

    if (channels_ == 2) {
        std::memcpy(dst, src, n * 2 * sizeof(float));
    } else {
        // Upmix stereo -> device channels: front-left / front-right carry the
        // signal, remaining channels (center/LFE/surround) stay silent.
        for (UINT32 i = 0; i < n; ++i) {
            const float l = src[i * 2];
            const float r = src[i * 2 + 1];
            float* d = dst + i * channels_;
            for (UINT32 c = 0; c < channels_; ++c) d[c] = 0.0f;
            if (channels_ >= 1) d[0] = l;
            if (channels_ >= 2) d[1] = r;
        }
    }

    render_->ReleaseBuffer(n, 0);
    return n;
}

} // namespace sso::audio
