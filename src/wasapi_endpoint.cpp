#include "recording_audio.h"

#include <audioclient.h>
#include <mmdeviceapi.h>
#include <mfapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>

namespace glimpshot {
namespace {

using Tick = std::int64_t;
using Microsoft::WRL::ComPtr;

PcmFormat ParseFormat(const WAVEFORMATEX& wave) {
    WORD tag = wave.wFormatTag;
    if (tag == WAVE_FORMAT_EXTENSIBLE && wave.cbSize >= sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX)) {
        const auto& ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE&>(wave);
        if (ext.SubFormat == MFAudioFormat_Float) tag = WAVE_FORMAT_IEEE_FLOAT;
        if (ext.SubFormat == MFAudioFormat_PCM) tag = WAVE_FORMAT_PCM;
    }
    if ((tag != WAVE_FORMAT_PCM && tag != WAVE_FORMAT_IEEE_FLOAT) || wave.wBitsPerSample % 8 ||
        wave.nBlockAlign != wave.nChannels * wave.wBitsPerSample / 8) return {};
    return {wave.nSamplesPerSec, wave.nChannels, wave.wBitsPerSample / 8u, tag == WAVE_FORMAT_IEEE_FLOAT};
}

struct WasapiEndpoint final : AudioEndpoint {
    ComPtr<IAudioClient> client;
    ComPtr<IAudioCaptureClient> capture;
    PcmFormat format;
    Tick nextFrame{-1};
    bool running{};

    bool Open(bool loopback) override {
        ComPtr<IMMDeviceEnumerator> devices;
        ComPtr<IMMDevice> device;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&devices))) ||
            FAILED(devices->GetDefaultAudioEndpoint(loopback ? eRender : eCapture, eMultimedia, &device)) ||
            FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                    reinterpret_cast<void**>(client.GetAddressOf())))) return false;
        WAVEFORMATEX* wave{};
        if (FAILED(client->GetMixFormat(&wave))) return false;
        format = ParseFormat(*wave);
        const auto hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
            loopback ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0, kMediaSecond / 2, 0, wave, nullptr);
        CoTaskMemFree(wave);
        return format.Valid() && SUCCEEDED(hr) && SUCCEEDED(client->GetService(IID_PPV_ARGS(&capture)));
    }

    bool Start() override {
        nextFrame = -1;
        running = SUCCEEDED(client->Start());
        return running;
    }

    void Stop() noexcept override {
        if (running) {
            client->Stop();
            client->Reset();
            running = false;
        }
    }

    bool Poll(AudioMixer& mix, Tick origin) override {
        for (;;) {
            UINT32 available{};
            if (FAILED(capture->GetNextPacketSize(&available))) return false;
            if (!available) return true;
            BYTE* data{};
            UINT32 frames{};
            DWORD flags{};
            UINT64 timestamp{};
            const HRESULT hr = capture->GetBuffer(&data, &frames, &flags, nullptr, &timestamp);
            if (hr == AUDCLNT_S_BUFFER_EMPTY) return true;
            if (FAILED(hr)) return false;

            // WASAPI supplies the QPC of the first frame in 100 ns units.
            // Smooth tiny packet jitter, but retain actual gaps and clock drift.
            const Tick count = (static_cast<Tick>(frames) * kAudioRate + format.rate / 2) / format.rate;
            const Tick now = RecordingClock();
            const Tick time = static_cast<Tick>(timestamp);
            const bool invalid = (flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) != 0 ||
                                 time < now - kMediaSecond || time > now + kMediaSecond / 10;
            Tick first = invalid ? AudioFrameAt(now - origin) - count : AudioFrameAt(time - origin);
            if (nextFrame >= 0 && !(flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) &&
                std::abs(first - nextFrame) <= kAudioRate / 500) first = nextFrame;
            if (!(flags & AUDCLNT_BUFFERFLAGS_SILENT)) mix.Add(format, data, frames, first);
            nextFrame = first + count;
            if (FAILED(capture->ReleaseBuffer(frames))) return false;
        }
    }
};

} // namespace

std::unique_ptr<AudioEndpoint> CreateAudioEndpoint() {
    return std::make_unique<WasapiEndpoint>();
}

} // namespace glimpshot
