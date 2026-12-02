#pragma once

#include "image.h"

#include <memory>

namespace glimpshot {

bool ShowOcrDialog(HWND owner, std::shared_ptr<const Image> image, const wchar_t* title,
                   HWND* activeDialog = nullptr);

}  // namespace glimpshot
