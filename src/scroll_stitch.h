#pragma once

#include "image.h"

#include <optional>

namespace glimpshot {

enum class ScrollStitchStatus { Added, Unchanged, NoOverlap, Ambiguous, Limit, InvalidFrame };

class ScrollStitcher {
public:
    static bool CanStart(const Image& frame) noexcept;

    explicit ScrollStitcher(Image firstFrame);
    ScrollStitchStatus AddFrame(Image frame);
    const Image& Result() const noexcept;
    bool HasScrolled() const noexcept;

private:
    Image previous_;
    Image stitched_;
    std::optional<int> footerHeight_;
};

}  // namespace glimpshot
