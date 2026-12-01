#include "capture_overlay.h"

#include <commdlg.h>
#include <dwmapi.h>
#include <windowsx.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <initializer_list>
#include <memory>
#include <utility>

namespace glimpshot {
namespace {

constexpr wchar_t kOverlayClass[] = L"GlimpshotCaptureOverlay";

enum class Tool { Select, Rectangle, Arrow };
enum class Drag { None, Selection, Annotation, Toolbar };
enum class Action { Select, Rectangle, Arrow, Undo, Copy, Save, Pin, Cancel };

struct Annotation {
    Tool tool{};
    POINT from{};
    POINT to{};
};

constexpr std::array kButtons{
    Action::Select, Action::Rectangle, Action::Arrow, Action::Undo,
    Action::Copy, Action::Save, Action::Pin, Action::Cancel,
};
constexpr LONG kButtonWidth = 36;
constexpr LONG kToolbarHeight = 34;
constexpr LONG kIconSize = 20;

class DibSurface {
public:
    DibSurface() = default;
    DibSurface(const DibSurface&) = delete;
    DibSurface& operator=(const DibSurface&) = delete;

    ~DibSurface() {
        if (oldBitmap_ && oldBitmap_ != HGDI_ERROR) {
            SelectObject(dc, oldBitmap_);
        }
        if (bitmap_) {
            DeleteObject(bitmap_);
        }
        if (dc) {
            DeleteDC(dc);
        }
    }

    bool Create(int width, int height) {
        BITMAPINFO format{};
        format.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        format.bmiHeader.biWidth = width;
        format.bmiHeader.biHeight = -height;
        format.bmiHeader.biPlanes = 1;
        format.bmiHeader.biBitCount = 32;
        format.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        dc = CreateCompatibleDC(nullptr);
        if (!dc) {
            return false;
        }
        bitmap_ = CreateDIBSection(dc, &format, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!bitmap_ || !bits) {
            return false;
        }
        oldBitmap_ = SelectObject(dc, bitmap_);
        pixels = static_cast<std::uint32_t*>(bits);
        return oldBitmap_ && oldBitmap_ != HGDI_ERROR;
    }

    HDC dc{};
    std::uint32_t* pixels{};

private:
    HBITMAP bitmap_{};
    HGDIOBJ oldBitmap_{};
};

struct Overlay {
    HWND window{};
    HWND owner{};
    bool (*pinImage)(Image){};
    Image desktop;
    RECT desktopBounds{};
    DibSurface preview;
    std::vector<RECT> windowBounds;
    RECT selection{};
    RECT hoveredWindow{};
    POINT cursor{};
    POINT dragStart{};
    POINT dragEnd{};
    RECT toolbar{};
    Tool tool{Tool::Select};
    Drag drag{Drag::None};
    int hoveredButton{-1};
    int pressedButton{-1};
    bool finishing{};
    std::vector<Annotation> annotations;
    std::size_t annotationCount{};
};

std::shared_ptr<Overlay> activeOverlay;

RECT LocalDesktop(const Overlay& overlay) {
    return {0, 0, overlay.desktop.width, overlay.desktop.height};
}

RECT DragRectangle(const Overlay& overlay) {
    return {
        std::min(overlay.dragStart.x, overlay.dragEnd.x),
        std::min(overlay.dragStart.y, overlay.dragEnd.y),
        std::max(overlay.dragStart.x, overlay.dragEnd.x),
        std::max(overlay.dragStart.y, overlay.dragEnd.y)
    };
}

RECT MonitorAreaAt(const Overlay& overlay, POINT point) {
    point.x += overlay.desktopBounds.left;
    point.y += overlay.desktopBounds.top;
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    if (!GetMonitorInfoW(MonitorFromPoint(point, MONITOR_DEFAULTTONEAREST), &monitor)) {
        return LocalDesktop(overlay);
    }
    RECT bounds = monitor.rcMonitor;
    OffsetRect(&bounds, -overlay.desktopBounds.left, -overlay.desktopBounds.top);
    return bounds;
}

POINT ClampPoint(POINT point, RECT limits) {
    point.x = std::clamp(point.x, limits.left, limits.right);
    point.y = std::clamp(point.y, limits.top, limits.bottom);
    return point;
}

void PlaceToolbar(Overlay& overlay) {
    const RECT selection = overlay.selection;
    if (IsRectEmpty(&selection)) {
        overlay.toolbar = {};
        return;
    }

    const RECT area = MonitorAreaAt(overlay, {selection.right - 1, selection.bottom - 1});
    constexpr LONG kToolbarWidth = static_cast<LONG>(kButtons.size()) * kButtonWidth;
    const LONG width = std::min(kToolbarWidth, area.right - area.left);
    const LONG left = std::clamp(selection.right - width, area.left, area.right - width);
    LONG top = selection.bottom + 6;
    if (top + kToolbarHeight > area.bottom) {
        top = selection.top - kToolbarHeight - 6;
    }
    top = std::clamp(top, area.top, std::max(area.top, area.bottom - kToolbarHeight));
    overlay.toolbar = {left, top, left + width, top + kToolbarHeight};
}

RECT ButtonArea(const Overlay& overlay, int index) {
    const RECT bar = overlay.toolbar;
    const LONG width = bar.right - bar.left;
    const LONG count = static_cast<LONG>(kButtons.size());
    return {bar.left + width * index / count, bar.top,
            bar.left + width * (index + 1) / count, bar.bottom};
}

int ButtonAt(const Overlay& overlay, POINT point) {
    for (int index = 0; index < static_cast<int>(kButtons.size()); ++index) {
        const RECT button = ButtonArea(overlay, index);
        if (PtInRect(&button, point)) {
            return index;
        }
    }
    return -1;
}

bool IsButtonEnabled(const Overlay& overlay, Action action) {
    return (action != Action::Undo || overlay.annotationCount > 0) &&
           (action != Action::Pin || overlay.pinImage);
}

void SetToolbarHover(Overlay& overlay, int button) {
    if (button == overlay.hoveredButton) {
        return;
    }
    const int previous = std::exchange(overlay.hoveredButton, button);
    for (int changed : {previous, button}) {
        if (changed >= 0) {
            const RECT bounds = ButtonArea(overlay, changed);
            InvalidateRect(overlay.window, &bounds, FALSE);
        }
    }
    if (previous < 0 && button >= 0) {
        TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, overlay.window, 0};
        TrackMouseEvent(&tracking);
    }
}

void UpdateToolbarHover(Overlay& overlay, POINT point) {
    if (overlay.finishing || overlay.drag == Drag::Selection || overlay.drag == Drag::Annotation) {
        SetToolbarHover(overlay, -1);
        return;
    }
    const int button = ButtonAt(overlay, point);
    SetToolbarHover(overlay, button >= 0 && IsButtonEnabled(overlay, kButtons[button]) ? button : -1);
}

RECT WindowAt(const Overlay& overlay, POINT point) {
    for (const RECT& bounds : overlay.windowBounds) {
        if (PtInRect(&bounds, point)) {
            return bounds;
        }
    }
    return {};
}

BOOL CALLBACK CollectWindow(HWND window, LPARAM context) {
    auto& overlay = *reinterpret_cast<Overlay*>(context);
    if (window == overlay.owner || window == GetShellWindow() ||
        !IsWindowVisible(window) || IsIconic(window)) {
        return TRUE;
    }
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) &&
        cloaked != 0) {
        return TRUE;
    }
    RECT bounds{};
    if (FAILED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &bounds, sizeof(bounds))) &&
        !GetWindowRect(window, &bounds)) {
        return TRUE;
    }
    if (!IntersectRect(&bounds, &bounds, &overlay.desktopBounds) ||
        bounds.right - bounds.left < 12 || bounds.bottom - bounds.top < 12) {
        return TRUE;
    }
    OffsetRect(&bounds, -overlay.desktopBounds.left, -overlay.desktopBounds.top);
    try {
        overlay.windowBounds.push_back(bounds);
    } catch (...) {
        return FALSE;
    }
    return TRUE;
}

void FillColor(HDC dc, RECT rectangle, COLORREF color) {
    SetDCBrushColor(dc, color);
    FillRect(dc, &rectangle, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

void FrameColor(HDC dc, RECT rectangle, COLORREF color) {
    SetDCBrushColor(dc, color);
    FrameRect(dc, &rectangle, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

void DrawAnnotation(HDC dc, const Annotation& annotation, LONG offsetX, LONG offsetY) {
    const POINT from{annotation.from.x + offsetX, annotation.from.y + offsetY};
    const POINT to{annotation.to.x + offsetX, annotation.to.y + offsetY};
    if (annotation.tool == Tool::Rectangle) {
        Rectangle(dc, std::min(from.x, to.x), std::min(from.y, to.y),
                  std::max(from.x, to.x) + 1, std::max(from.y, to.y) + 1);
        return;
    }

    const double dx = to.x - from.x;
    const double dy = to.y - from.y;
    const double length = std::hypot(dx, dy);
    if (length == 0.0) {
        return;
    }
    const double head = std::min(14.0, length * 0.43);
    const double backX = head * dx / length;
    const double backY = head * dy / length;
    const auto leftX = static_cast<LONG>(std::lround(to.x - backX + backY * 0.55));
    const auto leftY = static_cast<LONG>(std::lround(to.y - backY - backX * 0.55));
    const auto rightX = static_cast<LONG>(std::lround(to.x - backX - backY * 0.55));
    const auto rightY = static_cast<LONG>(std::lround(to.y - backY + backX * 0.55));

    MoveToEx(dc, from.x, from.y, nullptr);
    LineTo(dc, to.x, to.y);
    MoveToEx(dc, leftX, leftY, nullptr);
    LineTo(dc, to.x, to.y);
    LineTo(dc, rightX, rightY);
}

bool DrawAnnotations(HDC dc, const Overlay& overlay, LONG offsetX, LONG offsetY, bool includeDraft) {
    const bool drawDraft = includeDraft && overlay.drag == Drag::Annotation;
    if (overlay.annotationCount == 0 && !drawDraft) {
        return true;
    }
    HPEN pen = CreatePen(PS_SOLID, 3, RGB(235, 60, 55));
    if (!pen) {
        return false;
    }
    const HGDIOBJ oldPen = SelectObject(dc, pen);
    const HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(HOLLOW_BRUSH));
    for (std::size_t index = 0; index < overlay.annotationCount; ++index) {
        DrawAnnotation(dc, overlay.annotations[index], offsetX, offsetY);
    }
    if (drawDraft) {
        DrawAnnotation(dc, Annotation{overlay.tool, overlay.dragStart, overlay.dragEnd},
                       offsetX, offsetY);
    }
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(pen);
    return true;
}

void DrawToolbarIcon(HDC dc, Action action, POINT position) {
    POINT previous{};
    if (!OffsetViewportOrgEx(dc, position.x, position.y, &previous)) {
        return;
    }
    const auto stroke = [dc](std::initializer_list<POINT> points) {
        Polyline(dc, points.begin(), static_cast<int>(points.size()));
    };
    switch (action) {
    case Action::Select:
        stroke({{3, 8}, {3, 3}, {8, 3}});
        stroke({{12, 3}, {17, 3}, {17, 8}});
        stroke({{3, 12}, {3, 17}, {8, 17}});
        stroke({{12, 17}, {17, 17}, {17, 12}});
        break;
    case Action::Rectangle:
        Rectangle(dc, 3, 4, 18, 17);
        break;
    case Action::Arrow:
        stroke({{4, 16}, {16, 4}});
        stroke({{9, 4}, {16, 4}, {16, 11}});
        break;
    case Action::Undo: {
        const POINT curve[]{{3, 8}, {8, 8}, {12, 6}, {15, 9}, {18, 12}, {16, 16}, {12, 16}};
        PolyBezier(dc, curve, static_cast<DWORD>(std::size(curve)));
        stroke({{7, 4}, {3, 8}, {7, 12}});
        break;
    }
    case Action::Copy:
        stroke({{7, 7}, {7, 3}, {17, 3}, {17, 13}, {13, 13}});
        Rectangle(dc, 3, 7, 14, 18);
        break;
    case Action::Save:
        stroke({{3, 3}, {15, 3}, {17, 5}, {17, 17}, {3, 17}, {3, 3}});
        stroke({{6, 3}, {6, 8}, {13, 8}, {13, 3}});
        stroke({{6, 17}, {6, 12}, {14, 12}, {14, 17}});
        break;
    case Action::Pin:
        stroke({{6, 3}, {14, 3}, {13, 6}, {13, 9}, {16, 12}, {16, 13},
                {4, 13}, {4, 12}, {7, 9}, {7, 6}, {6, 3}});
        stroke({{10, 13}, {10, 18}});
        break;
    case Action::Cancel:
        stroke({{5, 5}, {15, 15}});
        stroke({{15, 5}, {5, 15}});
        break;
    }
    SetViewportOrgEx(dc, previous.x, previous.y, nullptr);
}

void DrawToolbar(HDC dc, const Overlay& overlay) {
    const HPEN iconPen = CreatePen(PS_SOLID, 2, RGB(255, 255, 255));
    const HPEN disabledPen = CreatePen(PS_SOLID, 2, RGB(154, 164, 183));
    const HGDIOBJ normal = iconPen ? static_cast<HGDIOBJ>(iconPen) : GetStockObject(WHITE_PEN);
    const HGDIOBJ oldPen = SelectObject(dc, normal);
    const HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    for (int index = 0; index < static_cast<int>(kButtons.size()); ++index) {
        const RECT bounds = ButtonArea(overlay, index);
        const Action action = kButtons[index];
        const bool selected = (action == Action::Select && overlay.tool == Tool::Select) ||
                              (action == Action::Rectangle && overlay.tool == Tool::Rectangle) ||
                              (action == Action::Arrow && overlay.tool == Tool::Arrow);
        const bool disabled = !IsButtonEnabled(overlay, action);
        COLORREF background = selected ? RGB(36, 84, 169) : RGB(30, 37, 49);
        if (!disabled && overlay.hoveredButton == index) {
            background = selected ? RGB(55, 105, 188) : RGB(61, 77, 101);
            if (overlay.pressedButton == index) {
                background = RGB(51, 67, 92);
            }
        }
        FillColor(dc, bounds, background);
        SelectObject(dc, disabled && disabledPen ? static_cast<HGDIOBJ>(disabledPen) : normal);
        DrawToolbarIcon(dc, action, {
            bounds.left + (bounds.right - bounds.left - kIconSize) / 2,
            bounds.top + (bounds.bottom - bounds.top - kIconSize) / 2,
        });
    }
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    if (iconPen) DeleteObject(iconPen);
    if (disabledPen) DeleteObject(disabledPen);
}

RECT DimensionsArea(RECT selection) {
    return {
        selection.left,
        std::max(0L, selection.top - 24),
        selection.left + 112,
        std::max(0L, selection.top - 24) + 22
    };
}

void DrawDimensions(HDC dc, RECT selection) {
    wchar_t label[44]{};
    std::swprintf(label, std::size(label), L"%ld × %ld",
                  selection.right - selection.left, selection.bottom - selection.top);
    RECT box = DimensionsArea(selection);
    FillColor(dc, box, RGB(30, 37, 49));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    const HGDIOBJ oldFont = SelectObject(dc, GetStockObject(DEFAULT_GUI_FONT));
    DrawTextW(dc, label, -1, &box, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, oldFont);
}

bool IsChoosing(const Overlay& overlay) {
    const RECT dragged = DragRectangle(overlay);
    return overlay.drag == Drag::Selection && !IsRectEmpty(&dragged);
}

RECT VisibleSelection(const Overlay& overlay, bool choosing) {
    if (choosing) {
        return DragRectangle(overlay);
    }
    return IsRectEmpty(&overlay.selection) ? overlay.hoveredWindow : overlay.selection;
}

RECT MouseFeedbackArea(const Overlay& overlay) {
    if (overlay.drag == Drag::Annotation) {
        RECT draft = DragRectangle(overlay);
        InflateRect(&draft, 18, 18);
        return draft;
    }
    const bool choosing = IsChoosing(overlay);
    RECT area = VisibleSelection(overlay, choosing);
    if (!IsRectEmpty(&area)) {
        const RECT dimensions = DimensionsArea(area);
        UnionRect(&area, &area, &dimensions);
    }
    if (!choosing) {
        UnionRect(&area, &area, &overlay.toolbar);
    }
    return area;
}

void PaintFrozenFrame(Overlay& overlay, RECT dirty, RECT exposed) {
    const RECT bounds = LocalDesktop(overlay);
    if (!IntersectRect(&dirty, &dirty, &bounds)) {
        return;
    }
    GdiFlush();
    const auto stride = static_cast<std::size_t>(overlay.desktop.width);
    const auto* source = overlay.desktop.pixels.data();
    auto* target = overlay.preview.pixels;
    for (LONG y = dirty.top; y < dirty.bottom; ++y) {
        const auto offset = static_cast<std::size_t>(y) * stride;
        std::transform(source + offset + dirty.left, source + offset + dirty.right,
                       target + offset + dirty.left, [](std::uint32_t pixel) {
            return 0xff000000u | ((pixel >> 1u) & 0x007f7f7fu);
        });
    }
    if (IntersectRect(&exposed, &exposed, &dirty)) {
        for (LONG y = exposed.top; y < exposed.bottom; ++y) {
            const auto start = static_cast<std::size_t>(y) * stride + exposed.left;
            std::copy_n(source + start, exposed.right - exposed.left, target + start);
        }
    }
}

void PaintOverlay(Overlay& overlay) {
    PAINTSTRUCT paint{};
    const HDC windowDc = BeginPaint(overlay.window, &paint);
    if (!windowDc) {
        return;
    }
    const HDC dc = overlay.preview.dc;
    const RECT dirty = paint.rcPaint;
    const bool choosing = IsChoosing(overlay);
    const RECT visible = VisibleSelection(overlay, choosing);
    PaintFrozenFrame(overlay, dirty, visible);

    if (!IsRectEmpty(&visible)) {
        const int saved = SaveDC(dc);
        if (saved && !choosing && !IsRectEmpty(&overlay.selection)) {
            IntersectClipRect(dc, visible.left, visible.top, visible.right, visible.bottom);
            DrawAnnotations(dc, overlay, 0, 0, true);
        }
        if (saved) {
            RestoreDC(dc, saved);
        }
        FrameColor(dc, visible, RGB(113, 173, 255));
        DrawDimensions(dc, visible);
    }
    if (!IsRectEmpty(&overlay.toolbar) && !choosing) {
        DrawToolbar(dc, overlay);
    }

    BitBlt(windowDc, dirty.left, dirty.top, dirty.right - dirty.left, dirty.bottom - dirty.top,
           dc, dirty.left, dirty.top, SRCCOPY);
    EndPaint(overlay.window, &paint);
}

Image ComposedSelection(const Overlay& overlay) {
    Image result = CropImage(overlay.desktop, overlay.selection);
    if (result.Empty() || overlay.annotationCount == 0) {
        return result;
    }
    DibSurface surface;
    if (!surface.Create(result.width, result.height)) {
        return {};
    }
    const std::size_t bytes = result.pixels.size() * sizeof(result.pixels[0]);
    std::memcpy(surface.pixels, result.pixels.data(), bytes);
    if (!DrawAnnotations(surface.dc, overlay, -overlay.selection.left, -overlay.selection.top, false) ||
        !GdiFlush()) {
        return {};
    }
    std::memcpy(result.pixels.data(), surface.pixels, bytes);
    for (auto& pixel : result.pixels) {
        pixel |= 0xff000000u;
    }
    return result;
}

void ShowOverlayError(const Overlay& overlay, const wchar_t* message) {
    MessageBoxW(overlay.window ? overlay.window : overlay.owner, message,
                L"掠影", MB_OK | MB_ICONWARNING);
}

void Finish(Overlay& overlay, Action action) {
    if (overlay.finishing || IsRectEmpty(&overlay.selection) || overlay.drag != Drag::None) {
        return;
    }
    overlay.finishing = true;
    struct ResetFinishing {
        bool& value;
        ~ResetFinishing() { value = false; }
    } reset{overlay.finishing};

    Image result = ComposedSelection(overlay);
    if (result.Empty()) {
        ShowOverlayError(overlay, L"无法生成图片。请重试。");
        return;
    }

    bool success = false;
    if (action == Action::Copy) {
        success = CopyImageToClipboard(overlay.window, result);
    } else if (action == Action::Pin) {
        success = overlay.pinImage && overlay.pinImage(std::move(result));
    } else if (action == Action::Save) {
        std::array<wchar_t, 32768> path{};
        constexpr wchar_t kFilename[] = L"Glimpshot.png";
        std::copy(std::begin(kFilename), std::end(kFilename), path.begin());
        OPENFILENAMEW dialog{};
        dialog.lStructSize = sizeof(dialog);
        dialog.hwndOwner = overlay.window;
        dialog.lpstrFilter = L"PNG 图像 (*.png)\0*.png\0\0";
        dialog.lpstrFile = path.data();
        dialog.nMaxFile = static_cast<DWORD>(path.size());
        dialog.lpstrDefExt = L"png";
        dialog.Flags = OFN_EXPLORER | OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        if (!GetSaveFileNameW(&dialog)) {
            if (CommDlgExtendedError() != 0) {
                ShowOverlayError(overlay, L"无法打开保存窗口。请重试。");
            }
            return;
        }
        success = SaveImageAsPng(result, path.data());
    }

    if (success) {
        if (overlay.window) {
            DestroyWindow(overlay.window);
        }
        return;
    }
    const wchar_t* error = L"无法复制到剪贴板。请重试。";
    if (action == Action::Pin) {
        error = L"无法创建贴图。请重试。";
    } else if (action == Action::Save) {
        error = L"无法保存 PNG。请选择可写入的路径后重试。";
    }
    ShowOverlayError(overlay, error);
}

void SetSelection(Overlay& overlay, RECT selection) {
    overlay.selection = selection;
    overlay.annotations.clear();
    overlay.annotationCount = 0;
    PlaceToolbar(overlay);
    UpdateToolbarHover(overlay, overlay.cursor);
}

void AdjustSelection(Overlay& overlay, LONG x, LONG y) {
    const RECT bounds = LocalDesktop(overlay);
    if (IsRectEmpty(&overlay.selection)) {
        return;
    }
    RECT moved = overlay.selection;
    OffsetRect(&moved, x, y);
    if (moved.left < 0 || moved.top < 0 || moved.right > bounds.right || moved.bottom > bounds.bottom) {
        return;
    }
    overlay.selection = moved;
    for (Annotation& annotation : overlay.annotations) {
        annotation.from.x += x;
        annotation.from.y += y;
        annotation.to.x += x;
        annotation.to.y += y;
    }
    PlaceToolbar(overlay);
    if (overlay.hoveredButton >= 0) {
        UpdateToolbarHover(overlay, overlay.cursor);
    }
}

void Perform(Overlay& overlay, Action action) {
    switch (action) {
    case Action::Select:
        overlay.tool = Tool::Select;
        break;
    case Action::Rectangle:
        overlay.tool = Tool::Rectangle;
        break;
    case Action::Arrow:
        overlay.tool = Tool::Arrow;
        break;
    case Action::Undo:
        if (overlay.annotationCount > 0) {
            --overlay.annotationCount;
            if (overlay.hoveredButton >= 0) {
                UpdateToolbarHover(overlay, overlay.cursor);
            }
        }
        break;
    case Action::Copy:
    case Action::Save:
    case Action::Pin:
        if (action != Action::Pin || overlay.pinImage) {
            Finish(overlay, action);
        }
        break;
    case Action::Cancel:
        DestroyWindow(overlay.window);
        break;
    }
    if (overlay.window) {
        InvalidateRect(overlay.window, nullptr, FALSE);
    }
}

void MouseDown(Overlay& overlay, POINT point) {
    if (overlay.finishing || overlay.drag != Drag::None) {
        return;
    }
    overlay.pressedButton = ButtonAt(overlay, point);
    if (overlay.pressedButton >= 0) {
        overlay.drag = Drag::Toolbar;
    } else if (overlay.tool != Tool::Select && PtInRect(&overlay.selection, point)) {
        overlay.drag = Drag::Annotation;
    } else {
        overlay.drag = Drag::Selection;
    }
    overlay.dragStart = ClampPoint(point, LocalDesktop(overlay));
    overlay.dragEnd = overlay.dragStart;
    overlay.cursor = point;
    UpdateToolbarHover(overlay, point);
    SetCapture(overlay.window);
    InvalidateRect(overlay.window, nullptr, FALSE);
}

void MouseMove(Overlay& overlay, POINT point) {
    overlay.cursor = point;
    UpdateToolbarHover(overlay, point);
    const RECT previous = MouseFeedbackArea(overlay);
    if (overlay.drag == Drag::Selection) {
        overlay.dragEnd = ClampPoint(point, LocalDesktop(overlay));
    } else if (overlay.drag == Drag::Annotation) {
        overlay.dragEnd = ClampPoint(point, overlay.selection);
    } else if (overlay.drag == Drag::None && IsRectEmpty(&overlay.selection)) {
        const RECT hovered = WindowAt(overlay, point);
        if (EqualRect(&hovered, &overlay.hoveredWindow)) {
            return;
        }
        overlay.hoveredWindow = hovered;
    } else {
        return;
    }
    const RECT current = MouseFeedbackArea(overlay);
    RECT dirty{};
    if (UnionRect(&dirty, &previous, &current)) {
        InvalidateRect(overlay.window, &dirty, FALSE);
    }
}

void MouseUp(Overlay& overlay, POINT point) {
    MouseMove(overlay, point);
    const Drag drag = std::exchange(overlay.drag, Drag::None);
    const int button = std::exchange(overlay.pressedButton, -1);
    if (GetCapture() == overlay.window) {
        ReleaseCapture();
    }

    if (drag == Drag::Toolbar && button >= 0 && ButtonAt(overlay, point) == button) {
        Perform(overlay, kButtons[button]);
        return;
    }
    if (drag == Drag::Selection) {
        const RECT selection = DragRectangle(overlay);
        if (!IsRectEmpty(&selection)) {
            SetSelection(overlay, selection);
        } else if (overlay.dragStart.x == overlay.dragEnd.x && overlay.dragStart.y == overlay.dragEnd.y &&
                   !PtInRect(&overlay.selection, point)) {
            SetSelection(overlay, WindowAt(overlay, point));
        }
    }
    if (drag == Drag::Annotation &&
        (overlay.dragStart.x != overlay.dragEnd.x || overlay.dragStart.y != overlay.dragEnd.y)) {
        overlay.annotations.resize(overlay.annotationCount);
        overlay.annotations.push_back({overlay.tool, overlay.dragStart, overlay.dragEnd});
        ++overlay.annotationCount;
    }
    if (overlay.window) {
        UpdateToolbarHover(overlay, point);
        InvalidateRect(overlay.window, nullptr, FALSE);
    }
}

bool HandleKey(Overlay& overlay, WPARAM key) {
    if (overlay.finishing) {
        return false;
    }
    if (key == VK_ESCAPE) {
        Perform(overlay, Action::Cancel);
        return true;
    }
    if (overlay.drag != Drag::None) {
        return false;
    }
    if (key == VK_RETURN) {
        Perform(overlay, Action::Copy);
        return true;
    }

    if ((GetKeyState(VK_CONTROL) & 0x8000) != 0) {
        switch (key) {
        case 'C': Perform(overlay, Action::Copy); return true;
        case 'S': Perform(overlay, Action::Save); return true;
        case 'T': Perform(overlay, Action::Pin); return true;
        case 'Z': Perform(overlay, Action::Undo); return true;
        case 'Y':
            if (overlay.annotationCount < overlay.annotations.size()) {
                ++overlay.annotationCount;
                InvalidateRect(overlay.window, nullptr, FALSE);
            }
            return true;
        }
        return false;
    }
    switch (key) {
    case VK_LEFT: AdjustSelection(overlay, -1, 0); break;
    case VK_RIGHT: AdjustSelection(overlay, 1, 0); break;
    case VK_UP: AdjustSelection(overlay, 0, -1); break;
    case VK_DOWN: AdjustSelection(overlay, 0, 1); break;
    case VK_SPACE: SetSelection(overlay, MonitorAreaAt(overlay, overlay.cursor)); break;
    default: return false;
    }
    InvalidateRect(overlay.window, nullptr, FALSE);
    return true;
}

LRESULT CALLBACK OverlayProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    const auto overlay = activeOverlay;
    if (message == WM_NCCREATE && overlay) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        if (create->lpCreateParams != overlay.get()) {
            return FALSE;
        }
        overlay->window = window;
    }
    if (!overlay || overlay->window != window) {
        return DefWindowProcW(window, message, wParam, lParam);
    }
    try {
        switch (message) {
        case WM_LBUTTONDOWN:
            MouseDown(*overlay, {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
            return 0;
        case WM_MOUSEMOVE:
            MouseMove(*overlay, {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
            return 0;
        case WM_MOUSELEAVE:
            SetToolbarHover(*overlay, -1);
            return 0;
        case WM_LBUTTONUP:
            MouseUp(*overlay, {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
            return 0;
        case WM_LBUTTONDBLCLK: {
            const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            if (overlay->tool == Tool::Select && PtInRect(&overlay->selection, point) &&
                ButtonAt(*overlay, point) < 0) {
                Perform(*overlay, Action::Copy);
            } else {
                MouseDown(*overlay, point);
            }
            return 0;
        }
        case WM_RBUTTONUP:
            if (!overlay->finishing) {
                Perform(*overlay, Action::Cancel);
            }
            return 0;
        case WM_KEYDOWN:
            if (HandleKey(*overlay, wParam)) {
                return 0;
            }
            break;
        case WM_CAPTURECHANGED:
            if (overlay->drag != Drag::None) {
                overlay->drag = Drag::None;
                overlay->pressedButton = -1;
                SetToolbarHover(*overlay, -1);
                InvalidateRect(window, nullptr, FALSE);
            }
            return 0;
        case WM_CANCELMODE:
            if (GetCapture() == window) {
                ReleaseCapture();
            }
            return 0;
        case WM_PAINT:
            PaintOverlay(*overlay);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_GETMINMAXINFO: {
            auto* limits = reinterpret_cast<MINMAXINFO*>(lParam);
            limits->ptMaxTrackSize.x = std::max(limits->ptMaxTrackSize.x,
                                                static_cast<LONG>(overlay->desktop.width));
            limits->ptMaxTrackSize.y = std::max(limits->ptMaxTrackSize.y,
                                                static_cast<LONG>(overlay->desktop.height));
            return 0;
        }
        case WM_DISPLAYCHANGE:
            PostMessageW(window, WM_CLOSE, 0, 0);
            return 0;
        case WM_NCDESTROY:
            overlay->window = nullptr;
            activeOverlay.reset();
            break;
        }
    } catch (...) {
        ShowOverlayError(*overlay, L"截图操作失败。请重试。");
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

bool RegisterOverlayClass(HINSTANCE instance) {
    WNDCLASSEXW windowClass{};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.style = CS_DBLCLKS;
    windowClass.lpfnWndProc = OverlayProc;
    windowClass.hInstance = instance;
    windowClass.hCursor = LoadCursorW(nullptr, IDC_CROSS);
    windowClass.lpszClassName = kOverlayClass;
    return RegisterClassExW(&windowClass) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

} // namespace

bool ShowCaptureOverlay(HINSTANCE instance, HWND owner, bool (*pinImage)(Image)) {
    if (activeOverlay) {
        if (activeOverlay->window) {
            SetForegroundWindow(activeOverlay->window);
        }
        return true;
    }
    try {
        auto overlay = std::make_shared<Overlay>();
        overlay->owner = owner;
        overlay->pinImage = pinImage;
        overlay->desktop = CaptureDesktop(overlay->desktopBounds);
        if (overlay->desktop.Empty() ||
            !overlay->preview.Create(overlay->desktop.width, overlay->desktop.height) ||
            !RegisterOverlayClass(instance)) {
            return false;
        }
        EnumWindows(CollectWindow, reinterpret_cast<LPARAM>(overlay.get()));
        POINT cursor{};
        if (GetCursorPos(&cursor)) {
            overlay->cursor = {cursor.x - overlay->desktopBounds.left,
                               cursor.y - overlay->desktopBounds.top};
            overlay->hoveredWindow = WindowAt(*overlay, overlay->cursor);
        }

        activeOverlay = overlay;
        const RECT bounds = overlay->desktopBounds;
        const HWND window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kOverlayClass,
            L"掠影截图", WS_POPUP, bounds.left, bounds.top, overlay->desktop.width,
            overlay->desktop.height, owner, nullptr, instance, overlay.get());
        if (!window) {
            activeOverlay.reset();
            return false;
        }
        ShowWindow(window, SW_SHOW);
        SetForegroundWindow(window);
        SetFocus(window);
        UpdateWindow(window);
        return true;
    } catch (...) {
        CloseCaptureOverlay();
        return false;
    }
}

void CloseCaptureOverlay() {
    if (activeOverlay && activeOverlay->window) {
        DestroyWindow(activeOverlay->window);
    }
}

bool IsCaptureOverlayOpen() noexcept {
    return activeOverlay && activeOverlay->window;
}

} // namespace glimpshot
