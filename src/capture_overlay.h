#pragma once

#include "image.h"
#include "toolbar_layout.h"

#include <windows.h>

namespace glimpshot {

enum class CaptureMode { Annotate, AutoCopy, Custom, Ocr, PickColor, Repeat, Scroll, Gif };

bool ShowCaptureOverlay(HINSTANCE instance, HWND owner, bool (*pinImage)(Image),
                        CaptureMode mode = CaptureMode::Annotate,
                        void (*recordCapture)(const Image&) = nullptr,
                        bool showMagnifierInitially = false,
                        const ToolbarLayout& layout = kDefaultToolbarLayout);
void CloseCaptureOverlay();
bool IsCaptureOverlayOpen() noexcept;
bool HasLastCaptureRegion() noexcept;

} // namespace glimpshot
