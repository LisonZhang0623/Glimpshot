#pragma once

#include "image.h"

#include <cstddef>

namespace glimpshot {

bool ShowPinWindow(HINSTANCE instance, Image image);
void TogglePinWindows();
void CyclePinGroup();
// Creates and selects an empty group. Group indexes are zero-based.
bool CreatePinGroup();
void SelectPinGroup(std::size_t index);
std::size_t CurrentPinGroup() noexcept;
std::size_t PinGroupCount() noexcept;
// Whether pins in the active group are allowed to appear.
bool ArePinWindowsVisible() noexcept;
void CloseCurrentPinGroup();
void RestorePinWindowInput();
void ClosePinWindows();

}  // namespace glimpshot
