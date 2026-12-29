#include "synthetic_audio.h"
#include "recording_audio.h"

#include <array>
#include <cmath>

namespace glimpshot {

fixture::AudioState fixture::audio;

namespace {
using namespace fixture;

class SyntheticEndpoint final : public AudioEndpoint {
public:
    SyntheticEndpoint() { ++audio.devices; }
    ~SyntheticEndpoint() override { --audio.devices; }

    bool Open(bool loopback) override {
        render_ = loopback;
        source_ = render_ ? &audio.playback : &audio.microphone;
        ++source_->opens;
        return audio.failure != (render_ ? Failure::NoPlayback : Failure::DenyMicrophone);
    }

    bool Start() override {
        if (!render_ && audio.failure == Failure::StartMicrophone) return false;
        ++source_->starts;
        next_ = -1;
        return source_->running = true;
    }

    void Stop() noexcept override {
        if (source_ && source_->running) {
            ++source_->stops;
            source_->running = false;
        }
    }

    bool Poll(AudioMixer& mix, std::int64_t origin) override {
        if (!source_->running) return false;
        ++source_->polls;
        const auto now = AudioFrameAt(RecordingClock() - origin);
        if (render_ && audio.failure == Failure::DisconnectPlayback && now >= kAudioRate / 4) return false;
        if (next_ < 0) next_ = mix.Position();
        // 10 ms packets. A 300 Hz tone in the left channel and a mono 1 kHz
        // tone let the decoder test distinguish the two sources after mixing.
        while (next_ + 480 <= now) {
            if (render_) {
                std::array<float,882> tone{};
                for (unsigned i = 0; i < 441; ++i) tone[i*2] = 0.4f * std::sin(6.2831853f * i / 147);
                mix.Add({44100,2,4,true},reinterpret_cast<BYTE*>(tone.data()),441,next_);
            } else {
                std::array<short,160> tone{};
                for (unsigned i = 0; i < 160; ++i) tone[i] = static_cast<short>(12000 * std::sin(6.2831853f * i / 16));
                mix.Add({16000,1,2,false},reinterpret_cast<BYTE*>(tone.data()),160,next_);
            }
            next_ += 480;
        }
        return true;
    }

private:
    Source* source_{};
    bool render_{};
    std::int64_t next_{};
};
} // namespace

std::unique_ptr<AudioEndpoint> CreateAudioEndpoint() {
    return std::make_unique<SyntheticEndpoint>();
}

} // namespace glimpshot
