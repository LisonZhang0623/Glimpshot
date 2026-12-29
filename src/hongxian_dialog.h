#pragma once

#include "hongxian_tools.h"

namespace glimpshot::hongxian {

bool ShowDialog(HWND owner, Host host);
bool HasSession() noexcept;
bool RecordingActive();
void Revoke();
void CloseDialog();
bool HandleMessage(MSG& message);

} // namespace glimpshot::hongxian
