#include "recording_audio.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace glimpshot {
namespace {

using Tick = std::int64_t;

float ReadValue(const BYTE* data, const PcmFormat& format) noexcept {
    if (format.floating) {
        float value{};
        std::memcpy(&value, data, sizeof(value));
        return std::isfinite(value) ? std::clamp(value, -1.0f, 1.0f) : 0;
    }
    // PCM is signed, little-endian and left-aligned, including 24 valid bits
    // carried in a 32-bit container.
    std::int32_t value{};
    std::memcpy(reinterpret_cast<BYTE*>(&value) + 4 - format.bytesPerSample, data, format.bytesPerSample);
    return static_cast<float>(value) / 2147483648.0f;
}

} // namespace

Tick RecordingClock() noexcept {
    static const auto frequency = [] {
        LARGE_INTEGER value{};
        QueryPerformanceFrequency(&value);
        return value.QuadPart;
    }();
    LARGE_INTEGER counter{};
    QueryPerformanceCounter(&counter);
    return counter.QuadPart / frequency * kMediaSecond +
           counter.QuadPart % frequency * kMediaSecond / frequency;
}

bool PcmFormat::Valid() const noexcept {
    return rate >= 8000 && rate <= 384000 && channels && channels <= 32 &&
           (floating ? bytesPerSample == 4 : bytesPerSample >= 2 && bytesPerSample <= 4);
}

AudioMixer::AudioMixer(bool dual) : buffer_(2 * kCapacity), gain_(dual ? 0.5f : 1.0f) {}

void AudioMixer::Add(const PcmFormat& format, const BYTE* samples, unsigned frames, Tick firstFrame) {
    if (!samples || !frames || !format.Valid()) return;
    const auto length = (static_cast<Tick>(frames) * kAudioRate + format.rate / 2) / format.rate;
    const auto first = std::max<Tick>(0, position_ - firstFrame);
    const auto last = std::min(length, position_ + kCapacity - firstFrame);
    const auto sample = [&](unsigned index, unsigned channel) {
        const auto offset = static_cast<std::size_t>(index) * format.channels + channel;
        return ReadValue(samples + offset * format.bytesPerSample, format);
    };
    // Interpolate both sources onto the same 48 kHz stereo timeline. Duplicate
    // mono microphones, and fold the centre channel into the front pair.
    for (Tick i = first; i < last; ++i) {
        const auto source = i * format.rate;
        const auto left = static_cast<unsigned>(source / kAudioRate);
        const auto right = std::min(left + 1, frames - 1);
        const auto fraction = static_cast<float>(source % kAudioRate) / kAudioRate;
        const auto slot = static_cast<std::size_t>((firstFrame + i) % kCapacity) * 2;
        const auto interpolate = [&](unsigned channel) {
            const auto a = sample(left, channel);
            return a + (sample(right, channel) - a) * fraction;
        };
        const float center = format.channels >= 3 ? interpolate(2) * 0.7071f : 0;
        const float l = interpolate(0);
        const float r = format.channels == 1 ? l : interpolate(1);
        buffer_[slot] += (l + center) * gain_;
        buffer_[slot + 1] += (r + center) * gain_;
    }
}

void AudioMixer::Read(std::span<std::int16_t> stereo) noexcept {
    for (std::size_t i = 0; i + 1 < stereo.size(); i += 2, ++position_) {
        const auto slot = static_cast<std::size_t>(position_ % kCapacity) * 2;
        for (unsigned c = 0; c < 2; ++c) {
            stereo[i + c] = static_cast<std::int16_t>(std::clamp(buffer_[slot + c], -1.0f, 1.0f) * 32767);
            buffer_[slot + c] = 0;
        }
    }
}

void AudioMixer::ClearPending() noexcept {
    std::fill(buffer_.begin(), buffer_.end(), 0.0f);
}

RecordingAudio::RecordingAudio(bool system, bool microphone) :
    system_(system ? CreateAudioEndpoint() : nullptr),
    mic_(microphone ? CreateAudioEndpoint() : nullptr), mix_(system && microphone) {}

RecordingAudio::~RecordingAudio() { Stop(); }

const wchar_t* RecordingAudio::Open() {
    if (system_ && !system_->Open(true)) return L"系统声音";
    if (mic_ && !mic_->Open(false)) return L"麦克风";
    return nullptr;
}

const wchar_t* RecordingAudio::Start() {
    mix_.ClearPending();
    if (system_ && !system_->Start()) return L"系统声音";
    if (mic_ && !mic_->Start()) {
        Stop();
        return L"麦克风";
    }
    return nullptr;
}

const wchar_t* RecordingAudio::Poll(Tick origin) {
    if (system_ && !system_->Poll(mix_, origin)) return L"系统声音";
    if (mic_ && !mic_->Poll(mix_, origin)) return L"麦克风";
    return nullptr;
}

void RecordingAudio::Stop() noexcept {
    if (system_) system_->Stop();
    if (mic_) mic_->Stop();
}

HRESULT RecordingAudio::WriteUntil(VideoEncoder& writer, Tick end) {
    if (!system_ && !mic_) return S_OK;
    std::array<std::int16_t, 2048> samples{};
    while (mix_.Position() < AudioFrameAt(end)) {
        const auto count = std::min<Tick>(AudioFrameAt(end) - mix_.Position(), samples.size() / 2);
        auto output = std::span(samples).first(static_cast<std::size_t>(count * 2));
        mix_.Read(output);
        const HRESULT hr = writer.WriteAudio(output);
        if (FAILED(hr)) return hr;
    }
    return S_OK;
}

} // namespace glimpshot
