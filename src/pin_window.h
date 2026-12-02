#pragma once

#include "image.h"

#include <cstddef>

namespace glimpshot {

bool ShowPinWindow(HINSTANCE instance, Image image);
bool ShowClipboardColorPin(HINSTANCE instance, HWND owner);
bool CanRestoreClosedPin() noexcept;
bool RestoreClosedPin(HINSTANCE instance);
void TogglePinWindows();
void CyclePinGroup();
// Creates and selects an empty group. Group indexes are zero-based.
bool CreatePinGroup();
bool CanCreatePinGroup() noexcept;
bool DeleteEmptyCurrentPinGroup();
void SelectPinGroup(std::size_t index);
std::size_t CurrentPinGroup() noexcept;
std::size_t PinGroupCount() noexcept;
bool HasPinsInCurrentGroup() noexcept;
bool HasClickThroughPins() noexcept;
// Whether pins in the active group are allowed to appear.
bool ArePinWindowsVisible() noexcept;
void CloseCurrentPinGroup();
void RestorePinWindowInput();
void ClosePinWindows();

}  // namespace glimpshot
