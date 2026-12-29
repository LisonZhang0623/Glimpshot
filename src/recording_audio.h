#pragma once

#include "video_encoder.h"

#include <vector>

namespace glimpshot {

struct PcmFormat {
    unsigned rate{};
    unsigned channels{};
    unsigned bytesPerSample{};
    bool floating{};
    bool Valid() const noexcept;
};

// Add packets in capture time, read once both endpoints have had time to
// supply data. Unwritten slots are silent, including loopback when idle.
class AudioMixer {
public:
    explicit AudioMixer(bool dual);
    void Add(const PcmFormat& format, const BYTE* samples, unsigned frames, std::int64_t firstFrame);
    void Read(std::span<std::int16_t> stereo) noexcept;
    void ClearPending() noexcept;
    std::int64_t Position() const noexcept { return position_; }

private:
    static constexpr unsigned kCapacity = kAudioRate * 2;
    std::vector<float> buffer_;
    float gain_;
    std::int64_t position_{};
};

std::int64_t RecordingClock() noexcept;

inline std::int64_t AudioFrameAt(std::int64_t ticks) noexcept {
    return ticks * kAudioRate / kMediaSecond;
}

struct AudioEndpoint {
    virtual ~AudioEndpoint() = default;
    virtual bool Open(bool loopback) = 0;
    virtual bool Start() = 0;
    virtual void Stop() noexcept = 0;
    virtual bool Poll(AudioMixer& mix, std::int64_t origin) = 0;
};

// The app links WASAPI. Tests link a synthetic provider and no device code.
std::unique_ptr<AudioEndpoint> CreateAudioEndpoint();

class RecordingAudio {
public:
    RecordingAudio(bool system, bool microphone);
    ~RecordingAudio();
    RecordingAudio(const RecordingAudio&) = delete;
    RecordingAudio& operator=(const RecordingAudio&) = delete;
    // Return the name of the failing audio source, if any.
    const wchar_t* Open();
    const wchar_t* Start();
    const wchar_t* Poll(std::int64_t origin);
    void Stop() noexcept;
    HRESULT WriteUntil(VideoEncoder& writer, std::int64_t end);

private:
    std::unique_ptr<AudioEndpoint> system_, mic_;
    AudioMixer mix_;
};

} // namespace glimpshot
