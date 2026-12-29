#pragma once

#include <windows.h>

#include <algorithm>
#include <cstdint>

namespace glimpshot {

inline RECT RecordingWorkArea(RECT region) {
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (GetMonitorInfoW(MonitorFromRect(&region, MONITOR_DEFAULTTONEAREST), &info)) return info.rcWork;
    RECT area{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0);
    return area;
}

inline POINT RecordingPanelPosition(RECT selection, RECT work, LONG width, LONG height) {
    constexpr LONG gap = 8;
    width = std::min(width, work.right - work.left);
    height = std::min(height, work.bottom - work.top);
    const LONG x = std::clamp(selection.left, work.left, work.right - width);
    const LONG y = std::clamp(selection.top, work.top, work.bottom - height);
    if (static_cast<std::int64_t>(selection.right) + gap + width <= work.right)
        return {std::max(work.left, selection.right + gap), y};
    if (static_cast<std::int64_t>(selection.left) - gap - width >= work.left)
        return {std::min(work.right - width, selection.left - gap - width), y};
    if (static_cast<std::int64_t>(selection.bottom) + gap + height <= work.bottom)
        return {x, std::max(work.top, selection.bottom + gap)};
    if (static_cast<std::int64_t>(selection.top) - gap - height >= work.top)
        return {x, std::min(work.bottom - height, selection.top - gap - height)};
    return {work.right - width, work.bottom - height};
}

} // namespace glimpshot
