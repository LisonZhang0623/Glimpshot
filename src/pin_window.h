#pragma once

#include "image.h"

namespace glimpshot {

bool ShowPinWindow(HINSTANCE instance, Image image);
void RestorePinWindowInput();
void ClosePinWindows();

}  // namespace glimpshot
