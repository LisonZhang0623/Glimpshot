#pragma once

#include "video_encoder.h"

#include <atomic>
#include <functional>

namespace glimpshot {

enum class RecordingPhase { Starting, Recording, Paused, Finishing, Done };

struct ScreenRecording {
    RECT region{};
    bool systemAudio{}, microphone{}, pointer{}, overwrite{};
    std::wstring path;
    // Optional live authorization and duration bounds for an assisted recording.
    std::function<bool()> permitted;
    std::int64_t durationLimit{};

    std::atomic_bool stop{}, pause{};
    std::atomic<RecordingPhase> phase{RecordingPhase::Starting};
    std::atomic<std::int64_t> elapsed{};

    // Read only after the recording thread has finished.
    bool saved{};
    std::wstring problem;
    std::wstring recovery;

    using Capture = Image (*)(RECT, SIZE, bool);
    void Run(Capture capture = CaptureScreenRegion) noexcept;
    bool StopRequested() const { return stop || (permitted && !permitted()); }
};

} // namespace glimpshot
