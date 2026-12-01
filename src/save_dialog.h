#pragma once

#include "image.h"

namespace glimpshot {

enum class SaveDialogResult { Saved, Cancelled, Failed };

SaveDialogResult SaveImageWithDialog(HWND owner, const Image& image);

} // namespace glimpshot
