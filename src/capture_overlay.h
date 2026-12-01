#pragma once

#include "image.h"

#include <windows.h>

namespace glimpshot {

bool ShowCaptureOverlay(HINSTANCE instance, HWND owner, bool (*pinImage)(Image));
void CloseCaptureOverlay();
bool IsCaptureOverlayOpen() noexcept;

} // namespace glimpshot
