#pragma once

#include "image.h"

#include <windows.h>

namespace glimpshot {

enum class CaptureMode { Annotate, AutoCopy, Custom, Ocr, PickColor, Repeat, Scroll };

bool ShowCaptureOverlay(HINSTANCE instance, HWND owner, bool (*pinImage)(Image),
                        CaptureMode mode = CaptureMode::Annotate,
                        void (*recordCapture)(const Image&) = nullptr,
                        bool showMagnifierInitially = false);
void CloseCaptureOverlay();
bool IsCaptureOverlayOpen() noexcept;
bool HasLastCaptureRegion() noexcept;

} // namespace glimpshot
