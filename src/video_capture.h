#pragma once

#include "video_encoder.h"

namespace glimpshot {

bool StartVideoCapture(HWND owner, RECT region);
bool IsVideoCaptureOpen() noexcept;
bool IsVideoBusy() noexcept;
bool CanStopVideoCapture() noexcept;
void ActivateVideoCapture();
void StopVideoCapture();
void CloseVideoCapture();
bool HandleVideoDialogMessage(MSG& message);

} // namespace glimpshot
