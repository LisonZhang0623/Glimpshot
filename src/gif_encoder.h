#pragma once

#include "image.h"

#include <span>

namespace glimpshot {

struct GifFrame {
    Image image;
    unsigned delayCs{};
};

// Encodes opaque, equally sized frames with delays in hundredths of a second.
// A failed encode leaves the destination intact.
bool EncodeGif(std::span<const GifFrame> frames, const wchar_t* path);
SIZE GifOutputSize(RECT region) noexcept;

}  // namespace glimpshot
