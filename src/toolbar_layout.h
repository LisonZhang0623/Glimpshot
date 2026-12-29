#pragma once

#include <array>
#include <cstddef>
#include <string>
#include <string_view>

namespace glimpshot {

// The values below are stored in settings.ini. Append new actions before Count.
enum class ToolbarAction {
    Select, Rectangle, Arrow, Pen, Highlight, Text, Step, Mosaic, Redact, Color,
    PickColor, Magnifier, Undo, Copy, Save, Pin, Ocr, Cancel, Gif, Video, Count
};

constexpr std::size_t kToolbarActionCount = static_cast<std::size_t>(ToolbarAction::Count);

struct ToolbarLayout {
    std::array<ToolbarAction, kToolbarActionCount> order{};
    std::array<bool, kToolbarActionCount> visible{};
};

inline constexpr ToolbarLayout kDefaultToolbarLayout = [] {
    ToolbarLayout layout;
    for (std::size_t index = 0; index < kToolbarActionCount; ++index) {
        layout.order[index] = static_cast<ToolbarAction>(index);
        layout.visible[index] = true;
    }
    layout.order[kToolbarActionCount - 3] = ToolbarAction::Gif;
    layout.order[kToolbarActionCount - 2] = ToolbarAction::Video;
    layout.order[kToolbarActionCount - 1] = ToolbarAction::Cancel;
    return layout;
}();

const wchar_t* ToolbarActionLabel(ToolbarAction action) noexcept;
std::wstring SerializeToolbarLayout(const ToolbarLayout& layout);
ToolbarLayout ReadToolbarLayout(std::wstring_view saved) noexcept;

} // namespace glimpshot
