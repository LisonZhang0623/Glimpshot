#pragma once

#include "image.h"

namespace glimpshot {

bool StartScrollCapture(HWND owner, RECT screenRegion, Image firstFrame,
                        void (*recordCapture)(const Image&));
bool IsScrollCaptureOpen() noexcept;
void ActivateScrollCapture();
void CloseScrollCapture();

}  // namespace glimpshot
