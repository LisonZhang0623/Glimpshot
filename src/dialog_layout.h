#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace glimpshot {

inline HWND AddDialogControl(HWND dialog, DWORD exStyle, const wchar_t* type, const wchar_t* content,
                             DWORD style, RECT bounds, int id) {
    if (!MapDialogRect(dialog, &bounds)) {
        return nullptr;
    }
    const auto instance = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(dialog, GWLP_HINSTANCE));
    const HWND control = CreateWindowExW(exStyle, type, content, WS_VISIBLE | WS_CHILD | style,
        bounds.left, bounds.top, bounds.right - bounds.left, bounds.bottom - bounds.top, dialog,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
    if (control) {
        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), FALSE);
    }
    return control;
}

inline INT_PTR RunModalDialog(HWND owner, DLGPROC procedure, LPARAM context, short width, short height) {
    struct alignas(DWORD) EmptyDialogTemplate {
        DLGTEMPLATE dialog;
        WORD menu;
        WORD windowClass;
        WORD title;
    } layout{};
    layout.dialog.style = WS_CAPTION | WS_POPUP | WS_SYSMENU | DS_MODALFRAME | DS_CENTER;
    layout.dialog.cx = width;
    layout.dialog.cy = height;
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    return DialogBoxIndirectParamW(instance, &layout.dialog, owner, procedure, context);
}

}  // namespace glimpshot
