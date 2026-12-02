#include "pin_window.h"
#include "ocr_dialog.h"
#include "save_dialog.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <new>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace glimpshot {
namespace {

constexpr wchar_t kPinClassName[] = L"GlimpshotPinWindow";
constexpr UINT_PTR kDragTimer = 1;
constexpr double kZoomStep = 1.2;
constexpr double kLargestScale = 8.0;
constexpr double kSmallestLongEdge = 24.0;
constexpr std::size_t kMaxPinGroups = 16;

enum PinCommand : UINT {
    kCopy = 1,
    kSave,
    kOcr,
    kCopyColor,
    kZoomIn,
    kZoomOut,
    kOpacity100,
    kOpacity75,
    kOpacity50,
    kOpacity25,
    kClickThrough,
    kClose,
};

constexpr BYTE kOpacityValues[] = {255, 191, 128, 64};

struct Pin {
    std::shared_ptr<const Image> original;
    std::array<wchar_t, 8> colorCode{};
    std::size_t group = 0;
    double scale = 1.0;
    BYTE opacity = 255;
    bool clickThrough = false;
    bool dragging = false;
    POINT dragOffset{};
    int wheelDelta = 0;
};

struct ClosedPin {
    Pin pin;
    POINT position;
};

std::vector<HWND> pinWindows;
std::optional<ClosedPin> closedPin;
std::size_t currentPinGroup = 0;
std::size_t pinGroupCount = 1;
bool pinWindowsVisible = true;

Pin* GetPin(HWND window) noexcept {
    return reinterpret_cast<Pin*>(GetWindowLongPtrW(window, GWLP_USERDATA));
}

RECT WorkArea(POINT point) {
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    if (GetMonitorInfoW(MonitorFromPoint(point, MONITOR_DEFAULTTONEAREST), &monitor)) {
        return monitor.rcWork;
    }
    return RECT{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
}

double FitScale(const Image& image, RECT area) {
    const double x = static_cast<double>(std::max(1L, area.right - area.left)) / image.width;
    const double y = static_cast<double>(std::max(1L, area.bottom - area.top)) / image.height;
    return std::min(x, y);
}

SIZE ScaledSize(const Image& image, double scale) {
    return SIZE{
        std::max(1L, std::lround(image.width * scale)),
        std::max(1L, std::lround(image.height * scale)),
    };
}

POINT KeepInWorkArea(POINT position, SIZE size, RECT area) {
    return POINT{
        std::clamp(position.x, area.left, std::max(area.left, area.right - size.cx)),
        std::clamp(position.y, area.top, std::max(area.top, area.bottom - size.cy)),
    };
}

std::uint32_t PremultipliedPixel(std::uint32_t pixel) {
    const auto alpha = pixel >> 24;
    if (alpha == 255) {
        return pixel;
    }
    const auto blue = ((pixel & 0xff) * alpha + 127) / 255;
    const auto green = (((pixel >> 8) & 0xff) * alpha + 127) / 255;
    const auto red = (((pixel >> 16) & 0xff) * alpha + 127) / 255;
    return (alpha << 24) | (red << 16) | (green << 8) | blue;
}

bool PresentPin(HWND window, const Image& image, POINT position, SIZE size, BYTE opacity) {
    // Resolve the horizontal sampling once for every row.
    std::vector<std::size_t> sourceColumns;
    try {
        sourceColumns.resize(size.cx);
    } catch (const std::bad_alloc&) {
        return false;
    }
    for (LONG x = 0; x < size.cx; ++x) {
        sourceColumns[x] = static_cast<std::size_t>(x) * image.width / size.cx;
    }

    HDC source = CreateCompatibleDC(nullptr);
    if (!source) {
        return false;
    }

    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = size.cx;
    info.bmiHeader.biHeight = -size.cy;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bitmap = CreateDIBSection(source, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bitmap) {
        DeleteDC(source);
        return false;
    }

    HGDIOBJ previous = SelectObject(source, bitmap);
    bool updated = false;
    if (previous && previous != HGDI_ERROR) {
        auto* output = static_cast<std::uint32_t*>(bits);
        for (LONG y = 0; y < size.cy; ++y) {
            const auto sourceY = static_cast<std::uint64_t>(y) * image.height / size.cy;
            const auto* row = image.pixels.data() + sourceY * image.width;
            for (const auto sourceX : sourceColumns) {
                *output++ = PremultipliedPixel(row[sourceX]);
            }
        }

        POINT origin{};
        BLENDFUNCTION blend{AC_SRC_OVER, 0, opacity, AC_SRC_ALPHA};
        updated = UpdateLayeredWindow(window, nullptr, &position, &size, source, &origin,
                                      0, &blend, ULW_ALPHA) != FALSE;
        SelectObject(source, previous);
    }
    DeleteObject(bitmap);
    DeleteDC(source);
    return updated;
}

void ZoomPin(HWND window, Pin& pin, double factor, POINT anchor) {
    RECT current{};
    if (!GetWindowRect(window, &current)) {
        return;
    }

    const RECT area = WorkArea(anchor);
    const double largest = std::min(kLargestScale, FitScale(*pin.original, area));
    const double smallest = std::min({
        largest, 1.0, kSmallestLongEdge / std::max(pin.original->width, pin.original->height),
    });
    const double scale = std::clamp(pin.scale * factor, smallest, largest);
    const SIZE size = ScaledSize(*pin.original, scale);
    const auto width = current.right - current.left;
    const auto height = current.bottom - current.top;
    if (width == size.cx && height == size.cy) {
        pin.scale = scale;
        return;
    }

    // Keep the point under the pointer stationary unless the work area would cut it off.
    const double x = static_cast<double>(anchor.x - current.left) / width;
    const double y = static_cast<double>(anchor.y - current.top) / height;
    const POINT position = KeepInWorkArea(
        POINT{anchor.x - std::lround(x * size.cx), anchor.y - std::lround(y * size.cy)},
        size, area);
    if (PresentPin(window, *pin.original, position, size, pin.opacity)) {
        pin.scale = scale;
    }
}

void ChangeOpacity(HWND window, Pin& pin, BYTE opacity) {
    RECT current{};
    if (GetWindowRect(window, &current) &&
        PresentPin(window, *pin.original, POINT{current.left, current.top},
                   SIZE{current.right - current.left, current.bottom - current.top}, opacity)) {
        pin.opacity = opacity;
    }
}

void RefitPin(HWND window, Pin& pin) {
    RECT current{};
    if (!GetWindowRect(window, &current)) {
        return;
    }

    const POINT center{current.left + (current.right - current.left) / 2,
                       current.top + (current.bottom - current.top) / 2};
    const RECT area = WorkArea(center);
    const double scale = std::min(pin.scale, FitScale(*pin.original, area));
    const SIZE size = ScaledSize(*pin.original, scale);
    const POINT position = KeepInWorkArea({current.left, current.top}, size, area);
    if (size.cx != current.right - current.left || size.cy != current.bottom - current.top) {
        if (PresentPin(window, *pin.original, position, size, pin.opacity)) {
            pin.scale = scale;
        }
    } else if (position.x != current.left || position.y != current.top) {
        SetWindowPos(window, nullptr, position.x, position.y, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

void SetClickThrough(HWND window, Pin& pin, bool enabled) {
    auto style = GetWindowLongPtrW(window, GWL_EXSTYLE);
    style = enabled ? style | WS_EX_TRANSPARENT : style & ~static_cast<LONG_PTR>(WS_EX_TRANSPARENT);
    SetLastError(ERROR_SUCCESS);
    if (!SetWindowLongPtrW(window, GWL_EXSTYLE, style) && GetLastError() != ERROR_SUCCESS) {
        return;
    }
    pin.clickThrough = enabled;
    SetWindowPos(window, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

void StopDrag(HWND window, Pin& pin) {
    KillTimer(window, kDragTimer);
    pin.dragging = false;
}

void CloseSinglePin(HWND window, Pin& pin) {
    StopDrag(window, pin);
    RECT bounds{};
    const auto snapshot = GetWindowRect(window, &bounds)
        ? std::optional<ClosedPin>{ClosedPin{pin, {bounds.left, bounds.top}}} : std::nullopt;
    if (DestroyWindow(window) && snapshot) {
        closedPin = snapshot;
    }
}

bool ShouldShowPin(const Pin& pin) noexcept {
    return pinWindowsVisible && pin.group == currentPinGroup;
}

void ReconcilePinVisibility() {
    // Hide the previous group before showing any pins from the selected one.
    for (HWND window : pinWindows) {
        Pin* pin = GetPin(window);
        if (pin && !ShouldShowPin(*pin)) {
            if (pin->dragging) {
                StopDrag(window, *pin);
            }
            if (IsWindowVisible(window)) {
                ShowWindow(window, SW_HIDE);
            }
        }
    }
    for (HWND window : pinWindows) {
        const Pin* pin = GetPin(window);
        if (pin && ShouldShowPin(*pin) && !IsWindowVisible(window)) {
            ShowWindow(window, SW_SHOWNOACTIVATE);
        }
    }
}

void MoveDraggedPin(HWND window, const Pin& pin) {
    POINT point{};
    if (GetCursorPos(&point)) {
        SetWindowPos(window, nullptr, point.x - pin.dragOffset.x, point.y - pin.dragOffset.y,
                     0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

void ShowPinMenu(HWND window, const Pin& pin) {
    POINT cursor{};
    if (!GetCursorPos(&cursor)) {
        return;
    }
    HMENU menu = CreatePopupMenu();
    if (!menu) {
        return;
    }
    AppendMenuW(menu, MF_STRING, kCopy, L"复制原始图片");
    AppendMenuW(menu, MF_STRING, kSave, L"保存原始图片…");
    if (pin.colorCode[0]) {
        AppendMenuW(menu, MF_STRING, kCopyColor, L"复制色号");
    } else {
        AppendMenuW(menu, MF_STRING, kOcr, L"识别文字…");
    }
    AppendMenuW(menu, MF_STRING, kZoomIn, L"放大");
    AppendMenuW(menu, MF_STRING, kZoomOut, L"缩小");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kOpacity100, L"不透明度 100%");
    AppendMenuW(menu, MF_STRING, kOpacity75, L"不透明度 75%");
    AppendMenuW(menu, MF_STRING, kOpacity50, L"不透明度 50%");
    AppendMenuW(menu, MF_STRING, kOpacity25, L"不透明度 25%");
    for (UINT command = kOpacity100; command <= kOpacity25; ++command) {
        if (pin.opacity == kOpacityValues[command - kOpacity100]) {
            CheckMenuRadioItem(menu, kOpacity100, kOpacity25, command, MF_BYCOMMAND);
            break;
        }
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kClickThrough, L"启用鼠标穿透");
    AppendMenuW(menu, MF_STRING, kClose, L"关闭贴图");
    const auto command = static_cast<UINT>(TrackPopupMenuEx(
        menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, cursor.x, cursor.y, window, nullptr));
    DestroyMenu(menu);

    // The popup runs a nested message loop, so the pin may have closed in the meantime.
    Pin* current = GetPin(window);
    if (!current || !ShouldShowPin(*current)) {
        return;
    }
    switch (command) {
        case kCopy: {
            const auto image = current->original;
            if (!CopyImageToClipboard(window, *image)) {
                MessageBeep(MB_ICONWARNING);
            }
            break;
        }
        case kSave: {
            const auto image = current->original;
            if (SaveImageWithDialog(window, *image) == SaveDialogResult::Failed && IsWindow(window)) {
                MessageBoxW(window, L"无法保存 PNG。请选择可写入的路径后重试。",
                            L"掠影", MB_OK | MB_ICONWARNING);
            }
            break;
        }
        case kOcr: {
            const auto image = current->original;
            if (!ShowOcrDialog(window, image, L"贴图文字识别") && IsWindow(window)) {
                MessageBoxW(window, L"无法打开文字识别窗口。", L"掠影", MB_OK | MB_ICONWARNING);
            }
            break;
        }
        case kCopyColor: {
            const auto code = current->colorCode;
            if (!CopyTextToClipboard(window, code.data())) {
                MessageBeep(MB_ICONWARNING);
            }
            break;
        }
        case kZoomIn:
        case kZoomOut:
            ZoomPin(window, *current, command == kZoomIn ? kZoomStep : 1.0 / kZoomStep, cursor);
            break;
        case kOpacity100:
        case kOpacity75:
        case kOpacity50:
        case kOpacity25:
            ChangeOpacity(window, *current, kOpacityValues[command - kOpacity100]);
            break;
        case kClickThrough:
            SetClickThrough(window, *current, true);
            break;
        case kClose:
            CloseSinglePin(window, *current);
            break;
    }
}

LRESULT CALLBACK PinWindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    Pin* pin = GetPin(window);
    switch (message) {
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_LBUTTONDOWN:
            if (pin && ShouldShowPin(*pin)) {
                RECT current{};
                POINT point{};
                if (GetWindowRect(window, &current) && GetCursorPos(&point) &&
                    SetTimer(window, kDragTimer, 16, nullptr)) {
                    // A nonactivating window cannot rely on mouse capture outside its bounds.
                    pin->dragOffset = POINT{point.x - current.left, point.y - current.top};
                    pin->dragging = true;
                }
            }
            return 0;
        case WM_MOUSEMOVE:
            if (pin && pin->dragging && (wParam & MK_LBUTTON)) {
                MoveDraggedPin(window, *pin);
            }
            return 0;
        case WM_LBUTTONUP:
            if (pin && pin->dragging) {
                MoveDraggedPin(window, *pin);
                StopDrag(window, *pin);
            }
            return 0;
        case WM_LBUTTONDBLCLK:
            if (pin && !pin->clickThrough && ShouldShowPin(*pin) && IsWindowVisible(window)) {
                CloseSinglePin(window, *pin);
            }
            return 0;
        case WM_CLOSE:
            if (pin) {
                CloseSinglePin(window, *pin);
                return 0;
            }
            break;
        case WM_TIMER:
            if (pin && pin->dragging && wParam == kDragTimer) {
                const int button = GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON;
                if (GetAsyncKeyState(button) < 0) {
                    MoveDraggedPin(window, *pin);
                } else {
                    StopDrag(window, *pin);
                }
                return 0;
            }
            break;
        case WM_MOUSEWHEEL:
            if (pin && ShouldShowPin(*pin)) {
                pin->wheelDelta += GET_WHEEL_DELTA_WPARAM(wParam);
                const int steps = pin->wheelDelta / WHEEL_DELTA;
                pin->wheelDelta %= WHEEL_DELTA;
                POINT cursor{};
                if (steps && GetCursorPos(&cursor)) {
                    ZoomPin(window, *pin, std::pow(kZoomStep, steps), cursor);
                }
            }
            return 0;
        case WM_RBUTTONUP:
            if (pin && ShouldShowPin(*pin)) {
                StopDrag(window, *pin);
                ShowPinMenu(window, *pin);
            }
            return 0;
        case WM_DISPLAYCHANGE:
        case WM_SETTINGCHANGE:
            if (pin && (message == WM_DISPLAYCHANGE || wParam == SPI_SETWORKAREA)) {
                StopDrag(window, *pin);
                RefitPin(window, *pin);
            }
            break;
        case WM_NCDESTROY:
            SetWindowLongPtrW(window, GWLP_USERDATA, 0);
            std::erase(pinWindows, window);
            delete pin;
            break;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

bool RegisterPinClass(HINSTANCE instance) {
    WNDCLASSEXW windowClass{};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.style = CS_DBLCLKS;
    windowClass.lpfnWndProc = PinWindowProc;
    windowClass.hInstance = instance;
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.lpszClassName = kPinClassName;
    return RegisterClassExW(&windowClass) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

bool CreatePinWindow(HINSTANCE instance, Pin state, POINT position) {
    if (!RegisterPinClass(instance)) {
        return false;
    }
    std::unique_ptr<Pin> pin;
    try {
        pin = std::make_unique<Pin>(std::move(state));
    } catch (const std::bad_alloc&) {
        return false;
    }
    const SIZE size = ScaledSize(*pin->original, pin->scale);
    const DWORD style = WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE |
                        (pin->clickThrough ? WS_EX_TRANSPARENT : 0);
    const HWND window = CreateWindowExW(style,
        kPinClassName, L"掠影贴图", WS_POPUP, position.x, position.y, size.cx, size.cy,
        nullptr, nullptr, instance, nullptr);
    if (!window) {
        return false;
    }
    if (!PresentPin(window, *pin->original, position, size, pin->opacity)) {
        DestroyWindow(window);
        return false;
    }
    try {
        pinWindows.push_back(window);
    } catch (const std::bad_alloc&) {
        DestroyWindow(window);
        return false;
    }

    SetLastError(ERROR_SUCCESS);
    if (!SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(pin.get())) &&
        GetLastError() != ERROR_SUCCESS) {
        DestroyWindow(window);
        return false;
    }
    const bool visible = ShouldShowPin(*pin);
    pin.release();
    if (visible) {
        ShowWindow(window, SW_SHOWNOACTIVATE);
    }
    return true;
}

bool ShowNewPin(HINSTANCE instance, Image image, std::array<wchar_t, 8> colorCode = {}) {
    if (image.Empty()) {
        return false;
    }
    POINT cursor{};
    GetCursorPos(&cursor);
    const RECT area = WorkArea(cursor);
    Pin pin;
    try {
        pin.original = std::make_shared<Image>(std::move(image));
    } catch (const std::bad_alloc&) {
        return false;
    }
    pin.colorCode = colorCode;
    pin.group = currentPinGroup;
    pin.scale = std::min(1.0, FitScale(*pin.original, area));
    const SIZE size = ScaledSize(*pin.original, pin.scale);
    const POINT position = KeepInWorkArea(
        POINT{cursor.x - size.cx / 2, cursor.y - size.cy / 2}, size, area);
    return CreatePinWindow(instance, std::move(pin), position);
}

std::optional<std::uint32_t> ParseColorCode(std::wstring_view text) noexcept {
    constexpr std::wstring_view whitespace = L" \t\r\n";
    const auto first = text.find_first_not_of(whitespace);
    if (first == text.npos) {
        return std::nullopt;
    }
    text = text.substr(first, text.find_last_not_of(whitespace) - first + 1);
    if ((text.size() != 4 && text.size() != 7) || text.front() != L'#') {
        return std::nullopt;
    }

    const bool shortCode = text.size() == 4;
    std::uint32_t color{};
    for (const wchar_t digit : text.substr(1)) {
        std::uint32_t value{};
        if (digit >= L'0' && digit <= L'9') value = digit - L'0';
        else if (digit >= L'a' && digit <= L'f') value = digit - L'a' + 10;
        else if (digit >= L'A' && digit <= L'F') value = digit - L'A' + 10;
        else return std::nullopt;
        color = shortCode ? (color << 8) | (value * 17) : (color << 4) | value;
    }
    return color;
}

std::optional<std::uint32_t> ReadClipboardColor(HWND owner) noexcept {
    if (!owner || !OpenClipboard(owner)) {
        return std::nullopt;
    }
    std::optional<std::uint32_t> color;
    if (const HGLOBAL handle = GetClipboardData(CF_UNICODETEXT)) {
        const auto count = GlobalSize(handle) / sizeof(wchar_t);
        if (const auto* text = static_cast<const wchar_t*>(GlobalLock(handle))) {
            const auto* end = std::find(text, text + count, L'\0');
            if (end != text + count) {
                color = ParseColorCode(std::wstring_view(text, static_cast<std::size_t>(end - text)));
            }
            GlobalUnlock(handle);
        }
    }
    CloseClipboard();
    return color;
}

std::array<wchar_t, 8> ColorCode(std::uint32_t color) noexcept {
    constexpr wchar_t digits[] = L"0123456789ABCDEF";
    std::array<wchar_t, 8> code{L'#'};
    for (std::size_t index = 1; index <= 6; ++index) {
        code[index] = digits[(color >> ((6 - index) * 4)) & 0xf];
    }
    return code;
}

Image MakeColorCard(std::uint32_t color, const std::array<wchar_t, 8>& code) {
    constexpr int width = 176;
    constexpr int height = 108;
    constexpr int swatchHeight = 76;
    Image image{width, height, {}};
    try {
        image.pixels.resize(width * height);
    } catch (const std::bad_alloc&) {
        return {};
    }
    const HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) {
        return {};
    }
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* bits{};
    const HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    const HGDIOBJ previous = bitmap ? SelectObject(dc, bitmap) : nullptr;
    bool drawn = false;
    if (previous && previous != HGDI_ERROR) {
        auto* pixels = static_cast<std::uint32_t*>(bits);
        std::fill_n(pixels, width * swatchHeight, 0xff000000u | color);
        std::fill_n(pixels + width * swatchHeight, width * (height - swatchHeight), 0xfff8fafcu);
        const HFONT font = CreateFontW(-18, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        const HGDIOBJ previousFont = SelectObject(dc, font ? font : GetStockObject(DEFAULT_GUI_FONT));
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(24, 32, 44));
        RECT label{0, swatchHeight, width, height};
        drawn = DrawTextW(dc, code.data(), 7, &label, DT_CENTER | DT_VCENTER | DT_SINGLELINE) && GdiFlush();
        if (drawn) {
            std::transform(pixels, pixels + image.pixels.size(), image.pixels.begin(),
                           [](std::uint32_t pixel) { return pixel | 0xff000000u; });
        }
        SelectObject(dc, previousFont);
        if (font) DeleteObject(font);
        SelectObject(dc, previous);
    }
    if (bitmap) DeleteObject(bitmap);
    DeleteDC(dc);
    return drawn ? std::move(image) : Image{};
}

}  // namespace

bool ShowPinWindow(HINSTANCE instance, Image image) {
    return ShowNewPin(instance, std::move(image));
}

bool ShowClipboardColorPin(HINSTANCE instance, HWND owner) {
    const auto color = ReadClipboardColor(owner);
    if (!color) {
        return false;
    }
    const auto code = ColorCode(*color);
    return ShowNewPin(instance, MakeColorCard(*color, code), code);
}

bool CanRestoreClosedPin() noexcept {
    return closedPin.has_value();
}

bool RestoreClosedPin(HINSTANCE instance) {
    if (!closedPin) {
        return false;
    }
    auto restore = *closedPin;
    restore.pin.wheelDelta = 0;
    const auto group = restore.pin.group;
    const SIZE size = ScaledSize(*restore.pin.original, restore.pin.scale);
    const RECT bounds{restore.position.x, restore.position.y,
                      restore.position.x + size.cx, restore.position.y + size.cy};
    if (!MonitorFromRect(&bounds, MONITOR_DEFAULTTONULL)) {
        const RECT area = WorkArea(restore.position);
        restore.pin.scale = std::min(restore.pin.scale, FitScale(*restore.pin.original, area));
        restore.position = KeepInWorkArea(restore.position, ScaledSize(*restore.pin.original, restore.pin.scale), area);
    }
    if (!CreatePinWindow(instance, std::move(restore.pin), restore.position)) {
        return false;
    }
    closedPin.reset();
    SelectPinGroup(group);
    return true;
}

void TogglePinWindows() {
    pinWindowsVisible = !pinWindowsVisible;
    ReconcilePinVisibility();
}

void CyclePinGroup() {
    SelectPinGroup((currentPinGroup + 1) % pinGroupCount);
}

bool CreatePinGroup() {
    if (!CanCreatePinGroup()) {
        return false;
    }
    ++pinGroupCount;
    SelectPinGroup(pinGroupCount - 1);
    return true;
}

bool CanCreatePinGroup() noexcept {
    return pinGroupCount < kMaxPinGroups;
}

bool DeleteEmptyCurrentPinGroup() {
    if (pinGroupCount == 1 || HasPinsInCurrentGroup()) {
        return false;
    }
    for (HWND window : pinWindows) {
        if (Pin* pin = GetPin(window); pin && pin->group > currentPinGroup) {
            --pin->group;
        }
    }
    if (closedPin && closedPin->pin.group == currentPinGroup) {
        closedPin.reset();
    } else if (closedPin && closedPin->pin.group > currentPinGroup) {
        --closedPin->pin.group;
    }
    --pinGroupCount;
    currentPinGroup = std::min(currentPinGroup, pinGroupCount - 1);
    ReconcilePinVisibility();
    return true;
}

void SelectPinGroup(std::size_t index) {
    if (index < pinGroupCount && index != currentPinGroup) {
        currentPinGroup = index;
        ReconcilePinVisibility();
    }
}

std::size_t CurrentPinGroup() noexcept {
    return currentPinGroup;
}

std::size_t PinGroupCount() noexcept {
    return pinGroupCount;
}

bool HasPinsInCurrentGroup() noexcept {
    return std::any_of(pinWindows.begin(), pinWindows.end(), [](HWND window) {
        const Pin* pin = GetPin(window);
        return pin && pin->group == currentPinGroup;
    });
}

bool HasClickThroughPins() noexcept {
    return std::any_of(pinWindows.begin(), pinWindows.end(), [](HWND window) {
        const Pin* pin = GetPin(window);
        return pin && pin->clickThrough;
    });
}

bool ArePinWindowsVisible() noexcept {
    return pinWindowsVisible;
}

void CloseCurrentPinGroup() {
    // WM_NCDESTROY erases the closing window from the list.
    for (std::size_t index = pinWindows.size(); index > 0; --index) {
        HWND window = pinWindows[index - 1];
        const Pin* pin = GetPin(window);
        if (pin && pin->group == currentPinGroup) {
            DestroyWindow(window);
        }
    }
}

void RestorePinWindowInput() {
    for (HWND window : pinWindows) {
        Pin* pin = GetPin(window);
        if (pin && pin->clickThrough) {
            SetClickThrough(window, *pin, false);
        }
    }
}

void ClosePinWindows() {
    closedPin.reset();
    auto closing = std::exchange(pinWindows, {});
    for (HWND window : closing) {
        DestroyWindow(window);
    }
}

}  // namespace glimpshot
