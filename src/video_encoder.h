#pragma once

#include "image.h"

#include <cstdint>
#include <memory>
#include <span>
#include <string>

namespace glimpshot {

inline constexpr std::int64_t kMediaSecond = 10'000'000;  // Media Foundation's 100 ns ticks.
inline constexpr unsigned kVideoFps = 24;
inline constexpr unsigned kAudioRate = 48000;

SIZE VideoOutputSize(RECT region) noexcept;

// Use on one COM-initialized thread. A recording stays private to the temporary
// file until both encoders are drained and the MP4 index has been written.
class VideoEncoder {
public:
    VideoEncoder();
    ~VideoEncoder();
    VideoEncoder(const VideoEncoder&) = delete;
    VideoEncoder& operator=(const VideoEncoder&) = delete;

    HRESULT Open(const std::wstring& destination, SIZE size, bool audio);
    HRESULT WriteFrame(const Image& frame, std::int64_t start, std::int64_t end);
    HRESULT WriteAudio(std::span<const std::int16_t> stereo);
    // On a rename failure, recovery receives the playable file next to destination.
    HRESULT Finish(bool overwrite, std::wstring& recovery);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace glimpshot
