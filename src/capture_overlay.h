#pragma once

#include "image.h"

#include <windows.h>

namespace glimpshot {

enum class CaptureMode { Annotate, AutoCopy, Custom };

bool ShowCaptureOverlay(HINSTANCE instance, HWND owner, bool (*pinImage)(Image),
                        CaptureMode mode = CaptureMode::Annotate,
                        void (*recordCapture)(const Image&) = nullptr);
void CloseCaptureOverlay();
bool IsCaptureOverlayOpen() noexcept;

} // namespace glimpshot
