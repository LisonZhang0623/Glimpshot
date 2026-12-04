#pragma once

#include "image.h"

namespace glimpshot {

bool StartGifCapture(HWND owner, RECT screenRegion);
bool IsGifCaptureOpen() noexcept;
bool IsGifSaveInProgress() noexcept;
void ActivateGifCapture();
void CloseGifCapture();

}  // namespace glimpshot
