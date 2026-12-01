#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace glimpshot {

enum class UpdateResult : WPARAM { Current, Available, Unavailable };

// Queues a check and posts the result in wParam of resultMessage.
bool StartUpdateCheck(HWND recipient, UINT resultMessage, unsigned major, unsigned minor, unsigned patch);

}  // namespace glimpshot
