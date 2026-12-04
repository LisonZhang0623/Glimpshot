#pragma once

#include "toolbar_layout.h"

#include <windows.h>

namespace glimpshot {

// Applies edits only after the child dialog is accepted. The caller controls persistence.
INT_PTR EditToolbarLayout(HWND owner, ToolbarLayout& layout);

} // namespace glimpshot
