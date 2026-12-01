#include "save_dialog.h"

#include <commdlg.h>

#include <algorithm>
#include <array>

namespace glimpshot {

SaveDialogResult SaveImageWithDialog(HWND owner, const Image& image) {
    if (image.Empty()) {
        return SaveDialogResult::Failed;
    }
    std::array<wchar_t, 32768> path{};
    constexpr wchar_t filename[] = L"Glimpshot.png";
    std::copy(std::begin(filename), std::end(filename), path.begin());
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = owner;
    dialog.lpstrFilter = L"PNG 图像 (*.png)\0*.png\0\0";
    dialog.lpstrFile = path.data();
    dialog.nMaxFile = static_cast<DWORD>(path.size());
    dialog.lpstrDefExt = L"png";
    dialog.Flags = OFN_EXPLORER | OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

    if (!GetSaveFileNameW(&dialog)) {
        return CommDlgExtendedError() == 0 ? SaveDialogResult::Cancelled : SaveDialogResult::Failed;
    }
    if (owner && !IsWindow(owner)) {
        return SaveDialogResult::Cancelled;
    }
    return SaveImageAsPng(image, path.data()) ? SaveDialogResult::Saved : SaveDialogResult::Failed;
}

} // namespace glimpshot
