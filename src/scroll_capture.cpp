#include "scroll_capture.h"

#include "save_dialog.h"
#include "scroll_stitch.h"

#include <dwmapi.h>
#include <windowsx.h>

#include <algorithm>
#include <array>
#include <cwchar>
#include <memory>
#include <optional>
#include <utility>

namespace glimpshot {
namespace {

constexpr wchar_t kWindowClass[] = L"GlimpshotScrollCapture";
constexpr UINT_PTR kSampleTimer = 1;
constexpr UINT kSampleIntervalMs = 160;
constexpr int kFinish = 1;
constexpr int kCopy = 2;
constexpr int kSave = 3;
constexpr int kClose = 4;

struct Session {
    Session(RECT region, Image frame, void (*record)(const Image&))
        : selection(region), stitcher(std::move(frame)), recordCapture(record) {}

    ~Session() {
        if (font) {
            DeleteObject(font);
        }
    }

    RECT selection;
    ScrollStitcher stitcher;
    void (*recordCapture)(const Image&);
    HWND window{};
    HWND status{};
    HWND finish{};
    HWND copy{};
    HWND save{};
    HWND close{};
    HWND scrollbar{};
    HFONT font{};
    RECT previewArea{};
    int scrollTop{};
    int displayWidth{};
    int displayHeight{};
    bool preview{};
    bool movingWindow{};
    bool samplingStopped{};
    bool unmatchedTail{};
    bool recorded{};
    bool saving{};
};

std::shared_ptr<Session> activeSession;

int Scale(HWND window, int size) {
    const UINT dpi = GetDpiForWindow(window);
    return MulDiv(size, dpi ? static_cast<int>(dpi) : 96, 96);
}

RECT WorkArea(RECT reference) {
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (GetMonitorInfoW(MonitorFromRect(&reference, MONITOR_DEFAULTTONEAREST), &info)) {
        return info.rcWork;
    }
    RECT area{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0);
    return area;
}

POINT WindowPosition(RECT selection, RECT work, int width, int height) {
    constexpr LONG gap = 8;
    const auto clampX = [&](LONG x) { return std::clamp(x, work.left, work.right - width); };
    const auto clampY = [&](LONG y) { return std::clamp(y, work.top, work.bottom - height); };
    if (selection.right + gap + width <= work.right) {
        return {selection.right + gap, clampY(selection.top)};
    }
    if (selection.left - gap - width >= work.left) {
        return {selection.left - gap - width, clampY(selection.top)};
    }
    if (selection.bottom + gap + height <= work.bottom) {
        return {clampX(selection.right - width), selection.bottom + gap};
    }
    if (selection.top - gap - height >= work.top) {
        return {clampX(selection.right - width), selection.top - gap - height};
    }
    return {work.right - width, work.bottom - height};
}

void SetStatus(Session& session, const wchar_t* text) {
    wchar_t current[160]{};
    GetWindowTextW(session.status, current, static_cast<int>(std::size(current)));
    if (std::wcscmp(current, text) != 0) {
        SetWindowTextW(session.status, text);
    }
}

void SetSizeStatus(Session& session, const wchar_t* format) {
    const Image& image = session.stitcher.Result();
    wchar_t status[160]{};
    std::swprintf(status, std::size(status), format, image.width, image.height);
    SetStatus(session, status);
}

void Layout(Session& session) {
    RECT client{};
    GetClientRect(session.window, &client);
    const auto scale = [&](int value) { return Scale(session.window, value); };
    const int margin = scale(10);
    const int buttonHeight = scale(27);
    const int buttonWidth = scale(94);
    const int statusHeight = scale(39);
    const int buttonY = margin + statusHeight + scale(4);
    const int closeX = std::max(margin, static_cast<int>(client.right) - margin - buttonWidth);
    const int actionX = std::max(margin, closeX - margin - buttonWidth);
    const int copyX = std::max(margin, actionX - margin - buttonWidth);
    MoveWindow(session.status, margin, margin, std::max(1L, client.right - 2 * margin),
               statusHeight, TRUE);
    MoveWindow(session.finish, actionX, buttonY, buttonWidth, buttonHeight, TRUE);
    MoveWindow(session.copy, copyX, buttonY, buttonWidth, buttonHeight, TRUE);
    MoveWindow(session.save, actionX, buttonY, buttonWidth, buttonHeight, TRUE);
    MoveWindow(session.close, closeX, buttonY, buttonWidth, buttonHeight, TRUE);

    if (session.preview) {
        const int scrollbarWidth = std::max(Scale(session.window, 16), 1);
        session.previewArea = {margin, buttonY + buttonHeight + margin,
                               std::max<LONG>(margin + 1, client.right - margin - scrollbarWidth),
                               std::max<LONG>(buttonY + buttonHeight + margin + 1, client.bottom - margin)};
        MoveWindow(session.scrollbar, session.previewArea.right, session.previewArea.top,
                   scrollbarWidth, session.previewArea.bottom - session.previewArea.top, TRUE);
        const Image& image = session.stitcher.Result();
        session.displayWidth = std::min<int>(image.width, session.previewArea.right - session.previewArea.left);
        session.displayHeight = std::max(1, MulDiv(image.height, session.displayWidth, image.width));
        const int viewport = session.previewArea.bottom - session.previewArea.top;
        session.scrollTop = std::clamp(session.scrollTop, 0, std::max(0, session.displayHeight - viewport));
        SCROLLINFO scroll{sizeof(SCROLLINFO), SIF_RANGE | SIF_PAGE | SIF_POS | SIF_DISABLENOSCROLL};
        scroll.nMax = session.displayHeight - 1;
        scroll.nPage = static_cast<UINT>(viewport);
        scroll.nPos = session.scrollTop;
        SetScrollInfo(session.scrollbar, SB_CTL, &scroll, TRUE);
        InvalidateRect(session.window, nullptr, TRUE);
    }
}

bool CreateControls(Session& session) {
    const auto instance = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(session.window, GWLP_HINSTANCE));
    const auto create = [&](const wchar_t* type, const wchar_t* text, DWORD style, int id) {
        return CreateWindowExW(0, type, text, WS_CHILD | style, 0, 0, 1, 1, session.window,
                               reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
    };
    session.status = create(L"STATIC", L"", WS_VISIBLE | SS_LEFT, 0);
    session.finish = create(L"BUTTON", L"完成并预览", WS_VISIBLE | BS_PUSHBUTTON, kFinish);
    session.copy = create(L"BUTTON", L"复制长图", BS_PUSHBUTTON, kCopy);
    session.save = create(L"BUTTON", L"保存 PNG", BS_PUSHBUTTON, kSave);
    session.close = create(L"BUTTON", L"取消", WS_VISIBLE | BS_PUSHBUTTON, kClose);
    session.scrollbar = create(L"SCROLLBAR", L"", SBS_VERT, 0);
    if (!session.status || !session.finish || !session.copy || !session.save ||
        !session.close || !session.scrollbar) {
        return false;
    }
    return true;
}

void SetControlFont(Session& session) {
    const HFONT font = CreateFontW(-Scale(session.window, 14), 0, 0, 0, FW_NORMAL,
                                   FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                   CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    for (HWND control : {session.status, session.finish, session.copy, session.save, session.close}) {
        const auto handle = font ? static_cast<HGDIOBJ>(font) : GetStockObject(DEFAULT_GUI_FONT);
        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(handle), TRUE);
    }
    if (session.font) {
        DeleteObject(session.font);
    }
    session.font = font;
}

void RestoreDuringCapture(HWND window) {
    SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

std::optional<Image> SampleRegion(Session& session, bool forced) {
    RECT panel{};
    RECT overlap{};
    if (!GetWindowRect(session.window, &panel)) {
        return std::nullopt;
    }
    if (!IntersectRect(&overlap, &panel, &session.selection)) {
        return CaptureScreenRegion(session.selection);
    }
    POINT cursor{};
    if (!forced && GetCursorPos(&cursor) && PtInRect(&panel, cursor)) {
        return std::nullopt;
    }

    // Under a full-screen selection the controls cannot always fit outside the capture.
    // Hide them for the sample and wait until DWM has applied the visibility change.
    ShowWindow(session.window, SW_HIDE);
    struct RestorePanel {
        HWND window;
        ~RestorePanel() { RestoreDuringCapture(window); }
    } restore{session.window};
    if (FAILED(DwmFlush())) {
        session.unmatchedTail = true;
        SetStatus(session, L"无法排除控制窗口。请将它拖到选区外。");
        return std::nullopt;
    }
    return CaptureScreenRegion(session.selection);
}

void CollectSample(Session& session, bool forced = false) {
    if (session.preview || session.movingWindow || session.samplingStopped) {
        return;
    }
    auto frame = SampleRegion(session, forced);
    if (!frame) {
        return;
    }
    if (frame->Empty()) {
        session.unmatchedTail = true;
        SetStatus(session, L"暂时无法采集实时选区。请确认目标窗口可见后重试。");
        return;
    }
    const auto status = session.stitcher.AddFrame(std::move(*frame));
    session.unmatchedTail = status != ScrollStitchStatus::Added && status != ScrollStitchStatus::Unchanged;
    switch (status) {
    case ScrollStitchStatus::Added:
        SetSizeStatus(session, L"已拼接 %d × %d 像素。可以继续缓慢向下滚动。");
        break;
    case ScrollStitchStatus::Unchanged:
        if (session.stitcher.HasScrolled()) {
            SetSizeStatus(session, L"已拼接 %d × %d 像素。等待继续向下滚动。");
        } else {
            SetStatus(session, L"请在目标窗口内缓慢向下滚动。");
        }
        break;
    case ScrollStitchStatus::NoOverlap:
        SetStatus(session, L"未找到可靠重叠。回到上次位置，再小步向下滚动。");
        break;
    case ScrollStitchStatus::Ambiguous:
        SetStatus(session, L"有多个可能的拼接位置。继续小步滚动，或完成已拍部分。");
        break;
    case ScrollStitchStatus::Limit:
        KillTimer(session.window, kSampleTimer);
        session.samplingStopped = true;
        SetStatus(session, L"这张长截图已达到大小上限。点击「完成并预览」。");
        break;
    case ScrollStitchStatus::InvalidFrame:
        SetStatus(session, L"无法取得与选区相同的实时画面。");
        break;
    }
}

void ShowPreview(Session& session) {
    if (session.preview) {
        return;
    }
    KillTimer(session.window, kSampleTimer);
    CollectSample(session, true);
    session.preview = true;
    SetWindowTextW(session.window, L"掠影 · 长截图预览");
    const auto style = GetWindowLongPtrW(session.window, GWL_STYLE);
    SetWindowLongPtrW(session.window, GWL_STYLE, style | WS_THICKFRAME | WS_MAXIMIZEBOX);
    const auto exStyle = GetWindowLongPtrW(session.window, GWL_EXSTYLE);
    SetWindowLongPtrW(session.window, GWL_EXSTYLE, exStyle & ~static_cast<LONG_PTR>(WS_EX_NOACTIVATE));
    ShowWindow(session.finish, SW_HIDE);
    ShowWindow(session.copy, SW_SHOW);
    ShowWindow(session.save, SW_SHOW);
    ShowWindow(session.scrollbar, SW_SHOW);
    SetWindowTextW(session.close, L"关闭");
    const wchar_t* summary = L"长截图 %d × %d 像素。滚轮可浏览，复制和保存使用原始尺寸。";
    if (!session.stitcher.HasScrolled()) {
        summary = L"初始选区 %d × %d 像素。此次没有可确认拼接的滚动帧。";
    } else if (session.unmatchedTail) {
        summary = L"长截图 %d × %d 像素。末尾有未确认的帧，此处预览已确认部分。";
    }
    SetSizeStatus(session, summary);

    RECT current{};
    GetWindowRect(session.window, &current);
    const RECT work = WorkArea(current);
    const LONG width = std::min<LONG>(Scale(session.window, 650), work.right - work.left);
    const LONG height = std::min<LONG>(Scale(session.window, 640), work.bottom - work.top);
    SetWindowPos(session.window, HWND_TOPMOST, std::clamp(current.left, work.left, work.right - width),
                 std::clamp(current.top, work.top, work.bottom - height), width, height,
                 SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    SetForegroundWindow(session.window);
    Layout(session);
}

void DrawPreview(Session& session) {
    PAINTSTRUCT paint{};
    const HDC dc = BeginPaint(session.window, &paint);
    if (dc && session.displayWidth > 0) {
        RECT dirty{};
        if (IntersectRect(&dirty, &paint.rcPaint, &session.previewArea)) {
            FillRect(dc, &dirty, GetSysColorBrush(COLOR_BTNFACE));
            const auto& image = session.stitcher.Result();
            const int previewHeight = session.previewArea.bottom - session.previewArea.top;
            const int start = std::clamp(MulDiv(session.scrollTop, image.width, session.displayWidth) - 1,
                                         0, image.height - 1);
            const int end = std::clamp(MulDiv(session.scrollTop + previewHeight, image.width,
                                              session.displayWidth) + 2, start + 1, image.height);
            const LONG left = session.previewArea.left +
                (session.previewArea.right - session.previewArea.left - session.displayWidth) / 2;
            const LONG top = session.previewArea.top + MulDiv(start, session.displayWidth, image.width) -
                             session.scrollTop;
            const int rows = end - start;
            const int height = std::max(1, MulDiv(end, session.displayWidth, image.width) -
                MulDiv(start, session.displayWidth, image.width));
            BITMAPINFO format{};
            format.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            format.bmiHeader.biWidth = image.width;
            format.bmiHeader.biHeight = -rows;
            format.bmiHeader.biPlanes = 1;
            format.bmiHeader.biBitCount = 32;
            format.bmiHeader.biCompression = BI_RGB;
            const auto* pixels = image.pixels.data() + static_cast<std::size_t>(start) * image.width;
            const int saved = SaveDC(dc);
            if (saved) {
                IntersectClipRect(dc, dirty.left, dirty.top, dirty.right, dirty.bottom);
                SetStretchBltMode(dc, HALFTONE);
                SetBrushOrgEx(dc, 0, 0, nullptr);
                StretchDIBits(dc, left, top, session.displayWidth, height, 0, 0, image.width, rows,
                              pixels, &format, DIB_RGB_COLORS, SRCCOPY);
                RestoreDC(dc, saved);
            }
        }
    }
    EndPaint(session.window, &paint);
}

void ScrollPreview(Session& session, int target) {
    SCROLLINFO info{sizeof(SCROLLINFO), SIF_RANGE | SIF_PAGE | SIF_POS};
    GetScrollInfo(session.scrollbar, SB_CTL, &info);
    const int limit = std::max(0, info.nMax + 1 - static_cast<int>(info.nPage));
    const int position = std::clamp(target, 0, limit);
    if (session.scrollTop != position) {
        session.scrollTop = position;
        info.fMask = SIF_POS;
        info.nPos = position;
        SetScrollInfo(session.scrollbar, SB_CTL, &info, TRUE);
        InvalidateRect(session.window, &session.previewArea, FALSE);
    }
}

void RememberResult(Session& session) {
    if (!session.recorded && session.recordCapture) {
        session.recorded = true;
        try {
            session.recordCapture(session.stitcher.Result());
        } catch (...) {
            // Saving or copying does not depend on optional capture history.
        }
    }
}

LRESULT CALLBACK ScrollWindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    const auto session = activeSession;
    if (message == WM_NCCREATE && session) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        if (create->lpCreateParams != session.get()) {
            return FALSE;
        }
        session->window = window;
    }
    if (!session || session->window != window) {
        return DefWindowProcW(window, message, wParam, lParam);
    }
    try {
        switch (message) {
        case WM_CREATE:
            return CreateControls(*session) ? 0 : -1;
        case WM_SIZE:
            if (session->status) {
                Layout(*session);
            }
            return 0;
        case WM_DPICHANGED: {
            const auto& position = *reinterpret_cast<const RECT*>(lParam);
            SetWindowPos(window, nullptr, position.left, position.top, position.right - position.left,
                         position.bottom - position.top, SWP_NOZORDER | SWP_NOACTIVATE);
            SetControlFont(*session);
            Layout(*session);
            return 0;
        }
        case WM_GETMINMAXINFO: {
            auto& limits = *reinterpret_cast<MINMAXINFO*>(lParam);
            limits.ptMinTrackSize.x = Scale(window, 360);
            limits.ptMinTrackSize.y = Scale(window, session->preview ? 240 : 120);
            return 0;
        }
        case WM_MOUSEACTIVATE:
            if (!session->preview) {
                return MA_NOACTIVATE;
            }
            break;
        case WM_ENTERSIZEMOVE:
            session->movingWindow = true;
            return 0;
        case WM_EXITSIZEMOVE:
            session->movingWindow = false;
            return 0;
        case WM_TIMER:
            if (wParam == kSampleTimer) {
                CollectSample(*session);
                return 0;
            }
            break;
        case WM_COMMAND:
            if (session->saving) {
                return 0;
            }
            switch (LOWORD(wParam)) {
            case kFinish:
                ShowPreview(*session);
                return 0;
            case kCopy:
                if (session->preview) {
                    if (CopyImageToClipboard(window, session->stitcher.Result())) {
                        RememberResult(*session);
                        SetStatus(*session, L"已将原始尺寸的长截图复制到剪贴板。");
                    } else {
                        SetStatus(*session, L"暂时无法写入剪贴板。请重试。");
                    }
                }
                return 0;
            case kSave:
                if (session->preview) {
                    session->saving = true;
                    const auto saved = SaveImageWithDialog(window, session->stitcher.Result());
                    session->saving = false;
                    if (session->window && saved == SaveDialogResult::Saved) {
                        RememberResult(*session);
                        SetStatus(*session, L"已保存原始尺寸的 PNG 长截图。");
                    } else if (session->window && saved == SaveDialogResult::Failed) {
                        SetStatus(*session, L"无法写入 PNG。请选择可写入的路径。");
                    }
                }
                return 0;
            case kClose:
                DestroyWindow(window);
                return 0;
            }
            break;
        case WM_VSCROLL:
            if (session->preview) {
                const int step = Scale(window, 42);
                const int page = session->previewArea.bottom - session->previewArea.top;
                switch (LOWORD(wParam)) {
                case SB_LINEUP: ScrollPreview(*session, session->scrollTop - step); break;
                case SB_LINEDOWN: ScrollPreview(*session, session->scrollTop + step); break;
                case SB_PAGEUP: ScrollPreview(*session, session->scrollTop - page); break;
                case SB_PAGEDOWN: ScrollPreview(*session, session->scrollTop + page); break;
                case SB_THUMBPOSITION:
                case SB_THUMBTRACK: {
                    SCROLLINFO scroll{sizeof(SCROLLINFO), SIF_TRACKPOS};
                    if (GetScrollInfo(session->scrollbar, SB_CTL, &scroll)) {
                        ScrollPreview(*session, scroll.nTrackPos);
                    }
                    break;
                }
                case SB_TOP: ScrollPreview(*session, 0); break;
                case SB_BOTTOM: ScrollPreview(*session, session->displayHeight); break;
                }
                return 0;
            }
            break;
        case WM_MOUSEWHEEL:
            if (session->preview) {
                ScrollPreview(*session, session->scrollTop -
                              MulDiv(GET_WHEEL_DELTA_WPARAM(wParam), Scale(window, 70), WHEEL_DELTA));
                return 0;
            }
            break;
        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE) {
                DestroyWindow(window);
                return 0;
            }
            break;
        case WM_PAINT:
            if (session->preview) {
                DrawPreview(*session);
                return 0;
            }
            break;
        case WM_DISPLAYCHANGE:
            if (!session->preview) {
                KillTimer(window, kSampleTimer);
                session->samplingStopped = true;
                session->unmatchedTail = true;
                SetStatus(*session, L"显示器布局已变化。可预览此前捕获的内容。");
            }
            return 0;
        case WM_NCDESTROY:
            KillTimer(window, kSampleTimer);
            session->window = nullptr;
            activeSession.reset();
            break;
        }
    } catch (...) {
        session->saving = false;
        if (session->window) {
            if (!session->preview) {
                KillTimer(session->window, kSampleTimer);
                session->samplingStopped = true;
                session->unmatchedTail = true;
            }
            SetStatus(*session, L"处理截图时出现错误。已保留此前捕获的内容。");
        }
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

bool RegisterScrollWindow(HINSTANCE instance) {
    WNDCLASSEXW type{};
    type.cbSize = sizeof(type);
    type.lpfnWndProc = ScrollWindowProc;
    type.hInstance = instance;
    type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    type.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
    type.lpszClassName = kWindowClass;
    return RegisterClassExW(&type) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

}  // namespace

bool StartScrollCapture(HWND owner, RECT screenRegion, Image firstFrame,
                        void (*recordCapture)(const Image&)) {
    if (activeSession || !ScrollStitcher::CanStart(firstFrame) ||
        firstFrame.width != screenRegion.right - screenRegion.left ||
        firstFrame.height != screenRegion.bottom - screenRegion.top) {
        return false;
    }
    try {
        const auto instance = GetModuleHandleW(nullptr);
        if (!RegisterScrollWindow(instance)) {
            return false;
        }
        const RECT area = WorkArea(screenRegion);
        if (IsRectEmpty(&area)) {
            return false;
        }
        auto session = std::make_shared<Session>(screenRegion, std::move(firstFrame), recordCapture);
        activeSession = session;
        const HWND window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            kWindowClass, L"掠影 · 滚动长截图", WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN,
            area.left, area.top, 1, 1, owner, nullptr, instance, session.get());
        if (!window) {
            activeSession.reset();
            return false;
        }
        const LONG width = std::min<LONG>(Scale(window, 430), area.right - area.left);
        const LONG height = std::min<LONG>(Scale(window, 130), area.bottom - area.top);
        const POINT position = WindowPosition(screenRegion, area, width, height);
        SetWindowPos(window, HWND_TOPMOST, position.x, position.y, width, height, SWP_NOACTIVATE);
        SetControlFont(*session);
        Layout(*session);
        SetStatus(*session, L"在目标窗口内缓慢向下滚动。确认重叠后会自动拼接。");
        if (!SetTimer(window, kSampleTimer, kSampleIntervalMs, nullptr)) {
            DestroyWindow(window);
            return false;
        }
        ShowWindow(window, SW_SHOWNOACTIVATE);
        return true;
    } catch (...) {
        CloseScrollCapture();
        return false;
    }
}

bool IsScrollCaptureOpen() noexcept {
    return activeSession && activeSession->window;
}

void ActivateScrollCapture() {
    if (IsScrollCaptureOpen()) {
        if (activeSession->preview) {
            ShowWindow(activeSession->window, SW_RESTORE);
            SetForegroundWindow(activeSession->window);
        } else {
            RestoreDuringCapture(activeSession->window);
        }
    }
}

void CloseScrollCapture() {
    if (IsScrollCaptureOpen()) {
        DestroyWindow(activeSession->window);
    }
}

}  // namespace glimpshot
