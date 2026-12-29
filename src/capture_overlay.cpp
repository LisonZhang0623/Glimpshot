#include "capture_overlay.h"

#include "annotation.h"
#include "dialog_layout.h"
#include "gif_capture.h"
#include "video_capture.h"
#include "ocr_dialog.h"
#include "save_dialog.h"
#include "scroll_capture.h"
#include "scroll_stitch.h"

#include <commctrl.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <objidl.h>
#include <gdiplus.h>
#include <shellscalingapi.h>
#include <windowsx.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <initializer_list>
#include <memory>
#include <optional>
#include <utility>

namespace glimpshot {
namespace {

constexpr wchar_t kOverlayClass[] = L"GlimpshotCaptureOverlay";

enum class Drag { None, Selection, Placement, Resize, ColorPick, Annotation, Toolbar, Palette };
using Action = ToolbarAction;
constexpr LONG kButtonWidth = 36;
constexpr LONG kToolbarHeight = 34;
constexpr LONG kIconSize = 20;
constexpr LONG kHandleRadius = 4;
constexpr LONG kHandleHitRadius = 7;
constexpr UINT_PTR kToolbarTipTimer = 1;
constexpr UINT kToolbarTipDelay = 600;
constexpr std::array kPaletteColors{
    RGB(229, 51, 65), RGB(249, 131, 52), RGB(255, 213, 57), RGB(45, 164, 92),
    RGB(65, 134, 247), RGB(142, 85, 226), RGB(255, 255, 255), RGB(0, 0, 0),
};
constexpr int kCustomColor = static_cast<int>(kPaletteColors.size());
constexpr int kColorChoiceCount = kCustomColor + 1;

class GdiplusSession {
public:
    GdiplusSession() {
        const Gdiplus::GdiplusStartupInput input;
        if (Gdiplus::GdiplusStartup(&token_, &input, nullptr) != Gdiplus::Ok) {
            token_ = 0;
        }
    }

    ~GdiplusSession() {
        if (token_) {
            Gdiplus::GdiplusShutdown(token_);
        }
    }

    GdiplusSession(const GdiplusSession&) = delete;
    GdiplusSession& operator=(const GdiplusSession&) = delete;

    bool Ready() const { return token_ != 0; }

private:
    ULONG_PTR token_{};
};

std::optional<Tool> ToolForAction(Action action) {
    switch (action) {
    case Action::Select: return Tool::Select;
    case Action::Rectangle: return Tool::Rectangle;
    case Action::Arrow: return Tool::Arrow;
    case Action::Pen: return Tool::Pen;
    case Action::Highlight: return Tool::Highlight;
    case Action::Text: return Tool::Text;
    case Action::Step: return Tool::Step;
    case Action::Mosaic: return Tool::Mosaic;
    case Action::Redact: return Tool::Redact;
    default: return std::nullopt;
    }
}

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

struct ToolbarTip {
    ~ToolbarTip() {
        if (font) {
            DeleteObject(font);
        }
    }

    int button{-1};
    ULONGLONG showAt{};
    RECT bounds{};
    HFONT font{};
};

struct ColorPalette {
    RECT bounds{};
    int focused{-1};
    int pressed{-1};
};

std::vector<Action> VisibleToolbarActions(const ToolbarLayout& layout) {
    std::vector<Action> actions;
    actions.reserve(kToolbarActionCount);
    auto visible = layout.visible;
    for (const Action action : layout.order) {
        const auto index = static_cast<std::size_t>(action);
        if (index < visible.size() && std::exchange(visible[index], false)) {
            actions.push_back(action);
        }
    }
    return actions;
}

struct Overlay {
    explicit Overlay(const ToolbarLayout& layout = kDefaultToolbarLayout)
        : buttons(VisibleToolbarActions(layout)) {}

    HWND window{};
    HWND owner{};
    bool (*pinImage)(Image){};
    void (*recordCapture)(const Image&){};
    void (*areaChosen)(RECT){};
    RECT authorizedArea{};
    CaptureMode mode{CaptureMode::Annotate};
    Image desktop;
    RECT desktopBounds{};
    DibSurface preview;
    std::vector<RECT> windowBounds;
    RECT selection{};
    RECT resizeStart{};
    unsigned resizeEdges{};
    RECT fixedPlacement{};
    RECT hoveredWindow{};
    POINT cursor{};
    POINT dragStart{};
    POINT dragEnd{};
    const std::vector<Action> buttons;
    RECT toolbar{};
    int toolbarScale{100};
    Tool tool{Tool::Select};
    Drag drag{Drag::None};
    int hoveredButton{-1};
    int pressedButton{-1};
    ToolbarTip tip;
    ColorPalette palette;
    bool ignoreDoubleClick{};
    bool pickingColor{};
    HWND annotationDialog{};
    bool editingAnnotation{};
    bool finishing{};
    bool showMagnifier{};
    bool mouseInClient{true};
    bool trackingMouseLeave{};
    Annotation draft;
    std::vector<Annotation> annotations;
    std::size_t annotationCount{};
};

std::shared_ptr<Overlay> activeOverlay;
RECT lastCaptureRegion{};
struct ScrollOutput {
    RECT region{};
    void (*recordCapture)(const Image&){};
};
ScrollOutput scrollOutput;

// Outlines and pen strokes share a color. Highlighter, text, redaction and steps have their own.
std::array<std::optional<COLORREF>, 5> selectedColors;

std::size_t ColorSlot(Tool tool) {
    switch (tool) {
    case Tool::Highlight: return 1;
    case Tool::Text: return 2;
    case Tool::Redact: return 3;
    case Tool::Step: return 4;
    default: return 0;
    }
}

std::optional<COLORREF> AnnotationColor(const Overlay& overlay) {
    const auto fallback = DefaultAnnotationColor(overlay.tool);
    if (!fallback) {
        return std::nullopt;
    }
    return selectedColors[ColorSlot(overlay.tool)].value_or(*fallback);
}

RECT LocalDesktop(const Overlay& overlay) {
    return {0, 0, overlay.desktop.width, overlay.desktop.height};
}

bool IsPickingColor(const Overlay& overlay) {
    return overlay.pickingColor || overlay.mode == CaptureMode::PickColor;
}

RECT ScreenSelection(const Overlay& overlay) {
    RECT selection = overlay.selection;
    OffsetRect(&selection, overlay.desktopBounds.left, overlay.desktopBounds.top);
    return selection;
}

BOOL CALLBACK RemoveMonitorCoverage(HMONITOR, HDC, RECT* monitor, LPARAM data) {
    const auto uncovered = reinterpret_cast<HRGN>(data);
    const HRGN coverage = CreateRectRgnIndirect(monitor);
    if (!coverage) {
        return FALSE;
    }
    const int result = CombineRgn(uncovered, uncovered, coverage, RGN_DIFF);
    DeleteObject(coverage);
    return result != ERROR && result != NULLREGION;
}

bool CanRepeatRegion(RECT region, RECT desktop) {
    RECT clipped{};
    if (!IntersectRect(&clipped, &region, &desktop) || !EqualRect(&clipped, &region)) {
        return false;
    }
    const HRGN uncovered = CreateRectRgnIndirect(&region);
    if (!uncovered) {
        return false;
    }
    EnumDisplayMonitors(nullptr, &region, RemoveMonitorCoverage, reinterpret_cast<LPARAM>(uncovered));
    const bool covered = GetRgnBox(uncovered, &clipped) == NULLREGION;
    DeleteObject(uncovered);
    return covered;
}

enum ResizeEdge : unsigned { LeftEdge = 1, TopEdge = 2, RightEdge = 4, BottomEdge = 8 };

bool CanResizeSelection(const Overlay& overlay) {
    return !IsPickingColor(overlay) && !IsRectEmpty(&overlay.selection) && overlay.mode != CaptureMode::Custom;
}

unsigned ResizeEdgesAt(const Overlay& overlay, POINT point) {
    if (!CanResizeSelection(overlay)) {
        return 0;
    }
    const RECT area = overlay.selection;
    RECT hitArea = area;
    InflateRect(&hitArea, kHandleHitRadius, kHandleHitRadius);
    if (!PtInRect(&hitArea, point)) {
        return 0;
    }
    const LONG left = std::abs(point.x - area.left);
    const LONG right = std::abs(point.x - area.right);
    const LONG top = std::abs(point.y - area.top);
    const LONG bottom = std::abs(point.y - area.bottom);
    const unsigned horizontal = std::min(left, right) >= kHandleHitRadius ? 0u :
                                static_cast<unsigned>(left <= right ? LeftEdge : RightEdge);
    const unsigned vertical = std::min(top, bottom) >= kHandleHitRadius ? 0u :
                              static_cast<unsigned>(top <= bottom ? TopEdge : BottomEdge);
    return horizontal | vertical;
}

HCURSOR ResizeCursor(unsigned edges) {
    switch (edges) {
    case LeftEdge | TopEdge:
    case RightEdge | BottomEdge:
        return LoadCursorW(nullptr, IDC_SIZENWSE);
    case RightEdge | TopEdge:
    case LeftEdge | BottomEdge:
        return LoadCursorW(nullptr, IDC_SIZENESW);
    case LeftEdge:
    case RightEdge:
        return LoadCursorW(nullptr, IDC_SIZEWE);
    case TopEdge:
    case BottomEdge:
        return LoadCursorW(nullptr, IDC_SIZENS);
    default:
        return nullptr;
    }
}

bool ResizeSelection(Overlay& overlay, POINT point) {
    const RECT bounds = LocalDesktop(overlay);
    RECT next = overlay.resizeStart;
    const LONG x = point.x - overlay.dragStart.x;
    const LONG y = point.y - overlay.dragStart.y;
    const unsigned edges = overlay.resizeEdges;
    if (edges & LeftEdge) next.left = std::clamp(next.left + x, 0L, next.right - 1);
    if (edges & RightEdge) next.right = std::clamp(next.right + x, next.left + 1, bounds.right);
    if (edges & TopEdge) next.top = std::clamp(next.top + y, 0L, next.bottom - 1);
    if (edges & BottomEdge) next.bottom = std::clamp(next.bottom + y, next.top + 1, bounds.bottom);
    if (EqualRect(&overlay.selection, &next)) {
        return false;
    }
    overlay.selection = next;
    return true;
}

RECT FixedSelectionAt(RECT bounds, SIZE size, POINT center) {
    if (size.cx <= 0 || size.cy <= 0 ||
        size.cx > static_cast<std::int64_t>(bounds.right) - bounds.left ||
        size.cy > static_cast<std::int64_t>(bounds.bottom) - bounds.top) {
        return {};
    }
    const LONG left = static_cast<LONG>(std::clamp(static_cast<std::int64_t>(center.x) - size.cx / 2,
        static_cast<std::int64_t>(bounds.left), static_cast<std::int64_t>(bounds.right) - size.cx));
    const LONG top = static_cast<LONG>(std::clamp(static_cast<std::int64_t>(center.y) - size.cy / 2,
        static_cast<std::int64_t>(bounds.top), static_cast<std::int64_t>(bounds.bottom) - size.cy));
    return {left, top, left + size.cx, top + size.cy};
}

bool IsPlacingFixedSelection(const Overlay& overlay) {
    return !IsRectEmpty(&overlay.fixedPlacement);
}

RECT DragRectangle(const Overlay& overlay) {
    return {
        std::min(overlay.dragStart.x, overlay.dragEnd.x),
        std::min(overlay.dragStart.y, overlay.dragEnd.y),
        std::max(overlay.dragStart.x, overlay.dragEnd.x),
        std::max(overlay.dragStart.y, overlay.dragEnd.y)
    };
}

struct MonitorLayout {
    RECT bounds{};
    int scale{100};
};

MonitorLayout MonitorAt(const Overlay& overlay, POINT point) {
    point.x += overlay.desktopBounds.left;
    point.y += overlay.desktopBounds.top;
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    const HMONITOR handle = MonitorFromPoint(point, MONITOR_DEFAULTTONEAREST);
    if (!GetMonitorInfoW(handle, &monitor)) {
        return {LocalDesktop(overlay), 100};
    }
    RECT bounds = monitor.rcMonitor;
    OffsetRect(&bounds, -overlay.desktopBounds.left, -overlay.desktopBounds.top);
    const RECT desktop = LocalDesktop(overlay);
    IntersectRect(&bounds, &bounds, &desktop);
    DEVICE_SCALE_FACTOR scale = SCALE_100_PERCENT;
    GetScaleFactorForMonitor(handle, &scale);
    return {bounds, std::max(100, static_cast<int>(scale))};
}

LONG Scaled(LONG value, int scale) {
    return MulDiv(value, scale, 100);
}

POINT ClampPoint(POINT point, RECT limits) {
    point.x = std::clamp(point.x, limits.left, limits.right);
    point.y = std::clamp(point.y, limits.top, limits.bottom);
    return point;
}

void SetToolbarTipTarget(Overlay& overlay, int button) {
    auto& tip = overlay.tip;
    if (button == tip.button) {
        return;
    }
    KillTimer(overlay.window, kToolbarTipTimer);
    if (!IsRectEmpty(&tip.bounds)) {
        InvalidateRect(overlay.window, &tip.bounds, FALSE);
        tip.bounds = {};
    }
    if (tip.font) {
        DeleteObject(std::exchange(tip.font, nullptr));
    }
    tip.button = -1;
    if (button >= 0) {
        tip.showAt = GetTickCount64() + kToolbarTipDelay;
        if (SetTimer(overlay.window, kToolbarTipTimer, kToolbarTipDelay, nullptr)) {
            tip.button = button;
        }
    }
}

void CloseColorPalette(Overlay& overlay) {
    if (!IsRectEmpty(&overlay.palette.bounds)) {
        InvalidateRect(overlay.window, &overlay.palette.bounds, FALSE);
        InvalidateRect(overlay.window, &overlay.toolbar, FALSE);
        overlay.palette = {};
        if (overlay.drag == Drag::Palette) {
            overlay.drag = Drag::None;
            if (GetCapture() == overlay.window) {
                ReleaseCapture();
            }
        }
    }
}

void PlaceToolbar(Overlay& overlay) {
    SetToolbarTipTarget(overlay, -1);
    CloseColorPalette(overlay);
    const RECT selection = overlay.selection;
    if (IsRectEmpty(&selection) || overlay.buttons.empty()) {
        overlay.toolbar = {};
        return;
    }

    const MonitorLayout monitor = MonitorAt(overlay, {selection.right - 1, selection.bottom - 1});
    const RECT area = monitor.bounds;
    overlay.toolbarScale = monitor.scale;
    const LONG width = std::min(Scaled(kButtonWidth, monitor.scale) * static_cast<LONG>(overlay.buttons.size()),
                                area.right - area.left);
    const LONG height = Scaled(kToolbarHeight, monitor.scale);
    const LONG gap = Scaled(6, monitor.scale);
    const LONG left = std::clamp(selection.right - width, area.left, area.right - width);
    LONG top = selection.bottom + gap;
    if (top + height > area.bottom) {
        top = selection.top - height - gap;
    }
    top = std::clamp(top, area.top, std::max(area.top, area.bottom - height));
    overlay.toolbar = {left, top, left + width, top + height};
}

RECT ButtonArea(const Overlay& overlay, int index) {
    if (index < 0 || static_cast<std::size_t>(index) >= overlay.buttons.size()) {
        return {};
    }
    const RECT bar = overlay.toolbar;
    const LONG width = bar.right - bar.left;
    const LONG count = static_cast<LONG>(overlay.buttons.size());
    return {bar.left + width * index / count, bar.top,
            bar.left + width * (index + 1) / count, bar.bottom};
}

int ButtonAt(const Overlay& overlay, POINT point) {
    if (IsPickingColor(overlay)) {
        return -1;
    }
    for (int index = 0; index < static_cast<int>(overlay.buttons.size()); ++index) {
        const RECT button = ButtonArea(overlay, index);
        if (PtInRect(&button, point)) {
            return index;
        }
    }
    return -1;
}

RECT ColorChoiceArea(const Overlay& overlay, int index) {
    const RECT bounds = overlay.palette.bounds;
    const LONG width = bounds.right - bounds.left;
    return {bounds.left + width * index / kColorChoiceCount, bounds.top,
            bounds.left + width * (index + 1) / kColorChoiceCount, bounds.bottom};
}

int ColorChoiceAt(const Overlay& overlay, POINT point) {
    if (!PtInRect(&overlay.palette.bounds, point)) {
        return -1;
    }
    for (int index = 0; index < kColorChoiceCount; ++index) {
        const RECT bounds = ColorChoiceArea(overlay, index);
        if (PtInRect(&bounds, point)) {
            return index;
        }
    }
    return -1;
}

void FocusColorChoice(Overlay& overlay, int index) {
    if (index >= 0 && index != overlay.palette.focused) {
        overlay.palette.focused = index;
        InvalidateRect(overlay.window, &overlay.palette.bounds, FALSE);
    }
}

void ToggleColorPalette(Overlay& overlay) {
    if (!IsRectEmpty(&overlay.palette.bounds)) {
        CloseColorPalette(overlay);
        return;
    }
    const auto color = AnnotationColor(overlay);
    if (!color || IsRectEmpty(&overlay.selection)) {
        return;
    }
    const auto colorButton = std::find(overlay.buttons.begin(), overlay.buttons.end(), Action::Color);
    RECT button = ButtonArea(overlay, static_cast<int>(colorButton - overlay.buttons.begin()));
    if (IsRectEmpty(&button)) {
        const RECT area = overlay.selection;
        const LONG x = std::clamp(overlay.cursor.x, area.left, area.right - 1);
        const LONG y = std::clamp(overlay.cursor.y, area.top, area.bottom - 1);
        button = {x, y, x + 1, y + 1};
    }
    const POINT center{(button.left + button.right) / 2, (button.top + button.bottom) / 2};
    const auto monitor = MonitorAt(overlay, center);
    const RECT area = monitor.bounds;
    const LONG width = std::min(Scaled(29, monitor.scale) * kColorChoiceCount, area.right - area.left);
    const LONG height = Scaled(33, monitor.scale);
    const LONG gap = Scaled(4, monitor.scale);
    const LONG above = button.top - gap - height;
    const LONG below = button.bottom + gap;
    const bool preferAbove = button.bottom <= overlay.selection.top;
    LONG top = preferAbove ? above : below;
    if (top < area.top || top + height > area.bottom) {
        top = preferAbove ? below : above;
    }
    if (width < kColorChoiceCount * 8 || top < area.top || top + height > area.bottom) {
        return;
    }
    const LONG left = std::clamp(center.x - width / 2, area.left, area.right - width);
    overlay.palette.bounds = {left, top, left + width, top + height};
    const auto found = std::find(kPaletteColors.begin(), kPaletteColors.end(), *color);
    overlay.palette.focused = static_cast<int>(found - kPaletteColors.begin());
    SetToolbarTipTarget(overlay, -1);
    InvalidateRect(overlay.window, nullptr, FALSE);
}

bool IsButtonEnabled(const Overlay& overlay, Action action) {
    switch (action) {
    case Action::Undo: return overlay.annotationCount > 0;
    case Action::Pin: return overlay.pinImage != nullptr;
    case Action::Color: return AnnotationColor(overlay).has_value();
    case Action::Gif:
    case Action::Video:
        return !IsRectEmpty(&overlay.selection) && !IsGifCaptureOpen() && !IsVideoCaptureOpen();
    case Action::Count: return false;
    default: return true;
    }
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
}

void UpdateToolbarHover(Overlay& overlay, POINT point) {
    if (overlay.finishing || overlay.editingAnnotation || !overlay.mouseInClient ||
        overlay.drag == Drag::Selection || overlay.drag == Drag::Resize || overlay.drag == Drag::Annotation) {
        SetToolbarHover(overlay, -1);
        SetToolbarTipTarget(overlay, -1);
        return;
    }
    const bool paletteOpen = !IsRectEmpty(&overlay.palette.bounds);
    if (paletteOpen) {
        FocusColorChoice(overlay, ColorChoiceAt(overlay, point));
    }
    const int button = ButtonAt(overlay, point);
    SetToolbarHover(overlay, button >= 0 && IsButtonEnabled(overlay, overlay.buttons[button]) ? button : -1);
    SetToolbarTipTarget(overlay, overlay.drag == Drag::None && !paletteOpen ? button : -1);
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

void DrawSelectionHandles(HDC dc, RECT selection) {
    const LONG centerX = selection.left + (selection.right - selection.left) / 2;
    const LONG centerY = selection.top + (selection.bottom - selection.top) / 2;
    const std::array anchors{
        POINT{selection.left, selection.top}, POINT{centerX, selection.top}, POINT{selection.right, selection.top},
        POINT{selection.left, centerY}, POINT{selection.right, centerY},
        POINT{selection.left, selection.bottom}, POINT{centerX, selection.bottom}, POINT{selection.right, selection.bottom},
    };
    for (const POINT point : anchors) {
        const RECT handle{point.x - kHandleRadius, point.y - kHandleRadius,
                          point.x + kHandleRadius + 1, point.y + kHandleRadius + 1};
        FillColor(dc, handle, RGB(250, 252, 255));
        FrameColor(dc, handle, RGB(33, 86, 172));
    }
}

void DrawAnnotationGuide(HDC dc, const Overlay& overlay) {
    if (overlay.drag != Drag::Annotation ||
        (overlay.draft.tool != Tool::Mosaic && overlay.draft.tool != Tool::Redact)) {
        return;
    }
    RECT bounds = DragRectangle(overlay);
    if (IsRectEmpty(&bounds)) {
        return;
    }

    FrameColor(dc, bounds, RGB(250, 252, 255));
    InflateRect(&bounds, -1, -1);
    if (!IsRectEmpty(&bounds)) {
        FrameColor(dc, bounds, RGB(26, 33, 45));
    }
}

bool DrawAnnotations(HDC dc, const Overlay& overlay, POINT offset, bool includeDraft) {
    for (std::size_t index = 0; index < overlay.annotationCount; ++index) {
        if (!DrawAnnotation(dc, overlay.annotations[index], offset)) {
            return false;
        }
    }
    return !includeDraft || overlay.drag != Drag::Annotation || overlay.draft.tool == Tool::Text ||
           DrawAnnotation(dc, overlay.draft, offset);
}

void DrawToolbarIcon(Gdiplus::Graphics& graphics, const Gdiplus::Pen& pen, Action action) {
    const auto stroke = [&](std::initializer_list<Gdiplus::PointF> points) {
        graphics.DrawLines(&pen, points.begin(), static_cast<INT>(points.size()));
    };
    switch (action) {
    case Action::Select:
        stroke({{3.5f, 7.5f}, {3.5f, 3.5f}, {7.5f, 3.5f}});
        stroke({{12.5f, 3.5f}, {16.5f, 3.5f}, {16.5f, 7.5f}});
        stroke({{3.5f, 12.5f}, {3.5f, 16.5f}, {7.5f, 16.5f}});
        stroke({{12.5f, 16.5f}, {16.5f, 16.5f}, {16.5f, 12.5f}});
        break;
    case Action::Rectangle:
        graphics.DrawRectangle(&pen, 3.5f, 4.5f, 13.0f, 11.0f);
        break;
    case Action::Arrow:
        stroke({{4.5f, 15.5f}, {15.5f, 4.5f}});
        stroke({{9.5f, 4.5f}, {15.5f, 4.5f}, {15.5f, 10.5f}});
        break;
    case Action::Pen:
        stroke({{4, 12.5f}, {13, 3.5f}, {16.5f, 7}, {7.5f, 16}, {3.5f, 16.5f}, {4, 12.5f}});
        stroke({{10.5f, 6}, {14, 9.5f}});
        break;
    case Action::Highlight:
        stroke({{4.5f, 11}, {11.5f, 4}, {16, 8.5f}, {9, 15.5f}, {4.5f, 11}});
        stroke({{4.5f, 11}, {3.5f, 15}, {5, 16.5f}, {9, 15.5f}});
        stroke({{11.5f, 16.5f}, {16.5f, 16.5f}});
        break;
    case Action::Text:
        stroke({{4.5f, 6.5f}, {4.5f, 4.5f}, {15.5f, 4.5f}, {15.5f, 6.5f}});
        stroke({{10, 4.5f}, {10, 15.5f}});
        stroke({{7.5f, 15.5f}, {12.5f, 15.5f}});
        break;
    case Action::Step:
        graphics.DrawEllipse(&pen, 3.5f, 3.5f, 13.0f, 13.0f);
        stroke({{8.5f, 8}, {10.5f, 6.5f}, {10.5f, 13.5f}});
        break;
    case Action::Mosaic:
        graphics.DrawRectangle(&pen, 4.5f, 4.5f, 11.0f, 11.0f);
        stroke({{4.5f, 10}, {15.5f, 10}});
        stroke({{10, 4.5f}, {10, 15.5f}});
        break;
    case Action::Redact:
        graphics.DrawLine(&pen, 5.5f, 10.0f, 14.5f, 10.0f);
        break;
    case Action::Color:
        graphics.DrawRectangle(&pen, 3.5f, 3.5f, 13.0f, 13.0f);
        break;
    case Action::PickColor:
        stroke({{10.2f, 6}, {14, 10}, {17.1f, 6.9f}, {17.1f, 5.2f}, {14.8f, 3},
                {13.1f, 3}, {10.2f, 6}});
        stroke({{8.8f, 7.4f}, {12.6f, 11.4f}});
        stroke({{9.7f, 8.4f}, {4.5f, 13.6f}, {4, 16}, {6.4f, 15.5f}, {11.6f, 10.3f}});
        break;
    case Action::Magnifier:
        graphics.DrawEllipse(&pen, 3.5f, 3.5f, 10.0f, 10.0f);
        stroke({{12, 12}, {16.5f, 16.5f}});
        stroke({{6.5f, 8.5f}, {10.5f, 8.5f}});
        stroke({{8.5f, 6.5f}, {8.5f, 10.5f}});
        break;
    case Action::Undo:
        graphics.DrawBezier(&pen, 4.0f, 8.0f, 20.0f, 5.0f, 18.0f, 16.0f, 12.0f, 16.0f);
        stroke({{8, 4}, {4, 8}, {8, 11.5f}});
        break;
    case Action::Copy:
        stroke({{7.5f, 7.5f}, {7.5f, 3.5f}, {16.5f, 3.5f}, {16.5f, 12.5f}, {12.5f, 12.5f}});
        graphics.DrawRectangle(&pen, 3.5f, 7.5f, 9.0f, 9.0f);
        break;
    case Action::Save:
        stroke({{3.5f, 3.5f}, {14.5f, 3.5f}, {16.5f, 5.5f}, {16.5f, 16.5f},
                {3.5f, 16.5f}, {3.5f, 3.5f}});
        stroke({{7, 3.5f}, {7, 7.5f}, {12.5f, 7.5f}, {12.5f, 3.5f}});
        stroke({{7, 16.5f}, {7, 12}, {13, 12}, {13, 16.5f}});
        break;
    case Action::Pin:
        stroke({{6, 3.5f}, {14, 3.5f}, {12.5f, 6}, {12.5f, 9}, {15.5f, 12.5f},
                {4.5f, 12.5f}, {7.5f, 9}, {7.5f, 6}, {6, 3.5f}});
        stroke({{10, 12.5f}, {10, 16.5f}});
        break;
    case Action::Ocr:
        stroke({{3.5f, 7.5f}, {3.5f, 3.5f}, {7.5f, 3.5f}});
        stroke({{12.5f, 3.5f}, {16.5f, 3.5f}, {16.5f, 7.5f}});
        stroke({{3.5f, 12.5f}, {3.5f, 16.5f}, {7.5f, 16.5f}});
        stroke({{12.5f, 16.5f}, {16.5f, 16.5f}, {16.5f, 12.5f}});
        stroke({{7, 8}, {13, 8}});
        stroke({{7, 12}, {11.5f, 12}});
        break;
    case Action::Cancel:
        stroke({{5, 5}, {15, 15}});
        stroke({{15, 5}, {5, 15}});
        break;
    case Action::Gif:
        graphics.DrawRectangle(&pen, 3.5f, 4.5f, 13.0f, 11.0f);
        stroke({{8.5f, 7.2f}, {13.2f, 10}, {8.5f, 12.8f}, {8.5f, 7.2f}});
        break;
    case Action::Video:
        graphics.DrawRectangle(&pen, 2.5f, 5.0f, 10.0f, 10.0f);
        stroke({{12.5f, 8.2f}, {17.5f, 5.5f}, {17.5f, 14.5f}, {12.5f, 11.8f}});
        graphics.DrawEllipse(&pen, 5.8f, 8.3f, 3.4f, 3.4f);
        break;
    case Action::Count:
        break;
    }
}

void DrawToolbar(HDC dc, const Overlay& overlay) {
    using Gdiplus::Color;
    Gdiplus::Graphics graphics(dc);
    Gdiplus::SolidBrush backgroundBrush(Color(30, 37, 49));
    const Color iconColor(255, 255, 255);
    Gdiplus::Pen pen(iconColor, 1.6f);
    pen.SetStartCap(Gdiplus::LineCapRound);
    pen.SetEndCap(Gdiplus::LineCapRound);
    pen.SetLineJoin(Gdiplus::LineJoinRound);
    for (int index = 0; index < static_cast<int>(overlay.buttons.size()); ++index) {
        const RECT bounds = ButtonArea(overlay, index);
        const Action action = overlay.buttons[index];
        const bool selected = ToolForAction(action) == overlay.tool ||
                              (action == Action::Magnifier && overlay.showMagnifier) ||
                              (action == Action::Color && !IsRectEmpty(&overlay.palette.bounds));
        const bool disabled = !IsButtonEnabled(overlay, action);
        Color background = selected ? Color(36, 84, 169) : Color(30, 37, 49);
        if (!disabled && overlay.hoveredButton == index) {
            background = selected ? Color(55, 105, 188) : Color(61, 77, 101);
            if (overlay.pressedButton == index) {
                background = Color(51, 67, 92);
            }
        }
        const LONG width = bounds.right - bounds.left;
        const LONG height = bounds.bottom - bounds.top;
        graphics.ResetTransform();
        graphics.SetSmoothingMode(Gdiplus::SmoothingModeNone);
        backgroundBrush.SetColor(background);
        graphics.FillRectangle(&backgroundBrush, static_cast<INT>(bounds.left), static_cast<INT>(bounds.top),
                               static_cast<INT>(width), static_cast<INT>(height));
        const LONG iconSize = std::min({Scaled(kIconSize, overlay.toolbarScale), width, height});
        if (iconSize > 0) {
            const float scale = static_cast<float>(iconSize) / kIconSize;
            const float left = static_cast<float>(bounds.left) + static_cast<float>(width - iconSize) / 2;
            const float top = static_cast<float>(bounds.top) + static_cast<float>(height - iconSize) / 2;
            const Gdiplus::Matrix transform(scale, 0, 0, scale, left, top);
            graphics.SetTransform(&transform);
            graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            pen.SetColor(disabled ? Color(154, 164, 183) : iconColor);
            pen.SetWidth(action == Action::Redact ? 5.5f : 1.6f);
            DrawToolbarIcon(graphics, pen, action);
            if (action == Action::Color && !disabled) {
                const auto color = *AnnotationColor(overlay);
                const Gdiplus::SolidBrush sample(Color(GetRValue(color), GetGValue(color), GetBValue(color)));
                graphics.FillRectangle(&sample, 6.0f, 6.0f, 8.0f, 8.0f);
            }
        }
    }
}

void ShowToolbarTip(Overlay& overlay) {
    auto& tip = overlay.tip;
    if (tip.button < 0 || GetTickCount64() < tip.showAt) {
        return;
    }
    KillTimer(overlay.window, kToolbarTipTimer);
    if (!overlay.mouseInClient || overlay.drag != Drag::None || overlay.editingAnnotation ||
        overlay.finishing || ButtonAt(overlay, overlay.cursor) != tip.button) {
        SetToolbarTipTarget(overlay, -1);
        return;
    }
    if (tip.font) {
        return;
    }

    const RECT button = ButtonArea(overlay, tip.button);
    const POINT center{button.left + (button.right - button.left) / 2,
                       button.top + (button.bottom - button.top) / 2};
    const auto monitor = MonitorAt(overlay, center);
    tip.font = CreateFontW(-Scaled(15, monitor.scale), 0, 0, 0, FW_NORMAL,
                           FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                           CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    if (!tip.font) {
        return;
    }

    const HDC dc = overlay.preview.dc;
    const auto oldFont = SelectObject(dc, tip.font);
    SIZE textSize{};
    const wchar_t* text = ToolbarActionLabel(overlay.buttons[tip.button]);
    const bool measured = oldFont && oldFont != HGDI_ERROR &&
        GetTextExtentPoint32W(dc, text, lstrlenW(text), &textSize);
    if (oldFont && oldFont != HGDI_ERROR) {
        SelectObject(dc, oldFont);
    }
    if (!measured || IsRectEmpty(&monitor.bounds)) {
        SetToolbarTipTarget(overlay, -1);
        return;
    }

    const LONG width = std::min(textSize.cx + Scaled(16, monitor.scale),
                                monitor.bounds.right - monitor.bounds.left);
    const LONG height = std::min(textSize.cy + Scaled(10, monitor.scale),
                                 monitor.bounds.bottom - monitor.bounds.top);
    const LONG gap = Scaled(6, monitor.scale);
    const LONG left = std::clamp(center.x - width / 2, monitor.bounds.left, monitor.bounds.right - width);
    LONG top = button.bottom + gap;
    if (top + height > monitor.bounds.bottom) {
        top = button.top - height - gap;
    }
    top = std::clamp(top, monitor.bounds.top, monitor.bounds.bottom - height);
    tip.bounds = {left, top, left + width, top + height};
    InvalidateRect(overlay.window, &tip.bounds, FALSE);
}

void DrawToolbarTip(HDC dc, const Overlay& overlay) {
    const auto& tip = overlay.tip;
    if (tip.button < 0 || static_cast<std::size_t>(tip.button) >= overlay.buttons.size() || !tip.font) {
        return;
    }
    FillColor(dc, tip.bounds, RGB(26, 33, 45));
    FrameColor(dc, tip.bounds, RGB(85, 97, 116));
    RECT textBounds = tip.bounds;
    textBounds.left += 2;
    textBounds.right -= 2;
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(250, 252, 255));
    const auto oldFont = SelectObject(dc, tip.font);
    DrawTextW(dc, ToolbarActionLabel(overlay.buttons[tip.button]), -1, &textBounds,
              DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(dc, oldFont);
}

void DrawColorPalette(HDC dc, const Overlay& overlay) {
    const auto chosen = AnnotationColor(overlay);
    for (int index = 0; index < kColorChoiceCount; ++index) {
        const RECT cell = ColorChoiceArea(overlay, index);
        const bool focused = index == overlay.palette.focused;
        FillColor(dc, cell, focused ? RGB(61, 77, 101) : RGB(30, 37, 49));
        const LONG side = std::min(Scaled(16, overlay.toolbarScale), cell.right - cell.left - 4);
        const LONG x = cell.left + (cell.right - cell.left - side) / 2;
        const LONG y = cell.top + (cell.bottom - cell.top - side) / 2;
        const RECT swatch{x, y, x + side, y + side};
        if (index == kCustomColor) {
            const LONG centerX = x + side / 2;
            const LONG centerY = y + side / 2;
            const LONG radius = side / 2 - 1;
            const auto ink = RGB(250, 252, 255);
            FillColor(dc, {centerX - radius, centerY, centerX + radius + 1, centerY + 1}, ink);
            FillColor(dc, {centerX, centerY - radius, centerX + 1, centerY + radius + 1}, ink);
        } else {
            FillColor(dc, swatch, kPaletteColors[index]);
            RECT border = swatch;
            InflateRect(&border, 1, 1);
            FrameColor(dc, border, RGB(120, 133, 155));
            if (chosen == kPaletteColors[index]) {
                InflateRect(&border, 1, 1);
                FrameColor(dc, border, RGB(250, 252, 255));
            }
        }
    }
    FrameColor(dc, overlay.palette.bounds, RGB(85, 97, 116));
}

RECT DimensionsArea(const Overlay& overlay, RECT selection) {
    const LONG width = IsPlacingFixedSelection(overlay) ? 214 : 112;
    const LONG left = std::min(selection.left, std::max(0L, overlay.desktop.width - width));
    return {
        left,
        std::max(0L, selection.top - 24),
        left + width,
        std::max(0L, selection.top - 24) + 22
    };
}

void DrawDimensions(HDC dc, const Overlay& overlay, RECT selection) {
    wchar_t label[44]{};
    std::swprintf(label, std::size(label),
                  IsPlacingFixedSelection(overlay) ? L"%ld × %ld · 单击或按 Enter" : L"%ld × %ld",
                  selection.right - selection.left, selection.bottom - selection.top);
    RECT box = DimensionsArea(overlay, selection);
    FillColor(dc, box, RGB(30, 37, 49));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    const HGDIOBJ oldFont = SelectObject(dc, GetStockObject(DEFAULT_GUI_FONT));
    DrawTextW(dc, label, -1, &box, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, oldFont);
}

bool IsChoosing(const Overlay& overlay) {
    const RECT dragged = DragRectangle(overlay);
    return IsPlacingFixedSelection(overlay) ||
           (overlay.drag == Drag::Selection && !IsRectEmpty(&dragged));
}

RECT VisibleSelection(const Overlay& overlay, bool choosing) {
    if (IsPickingColor(overlay)) {
        return {};
    }
    if (IsPlacingFixedSelection(overlay)) {
        return overlay.fixedPlacement;
    }
    if (choosing) {
        return DragRectangle(overlay);
    }
    return IsRectEmpty(&overlay.selection) ? overlay.hoveredWindow : overlay.selection;
}

constexpr LONG kMagnifierPixels = 9;
constexpr LONG kMagnifierCell = 8;
constexpr LONG kMagnifierPadding = 8;

struct MagnifierLayout {
    RECT panel{};
    RECT monitor{};
    LONG cell{};
    LONG padding{};
    int scale{};
};

MagnifierLayout MagnifierAtCursor(const Overlay& overlay) {
    const bool picking = IsPickingColor(overlay);
    if ((!overlay.showMagnifier && !picking) || !overlay.mouseInClient ||
        overlay.editingAnnotation || overlay.finishing ||
        !IsRectEmpty(&overlay.palette.bounds) ||
        overlay.drag == Drag::Annotation || overlay.drag == Drag::Toolbar ||
        (!picking && overlay.annotationCount != 0 && !IsChoosing(overlay)) ||
        ButtonAt(overlay, overlay.cursor) >= 0) {
        return {};
    }
    const MonitorLayout monitor = MonitorAt(overlay, overlay.cursor);
    const RECT area = monitor.bounds;
    const LONG gap = Scaled(16, monitor.scale);
    const LONG cell = Scaled(kMagnifierCell, monitor.scale);
    const LONG padding = Scaled(kMagnifierPadding, monitor.scale);
    const LONG width = kMagnifierPixels * cell + 2 * padding;
    const LONG height = width + Scaled(picking ? 32 : 16, monitor.scale);
    if (!PtInRect(&area, overlay.cursor) || area.right - area.left < width ||
        area.bottom - area.top < height) {
        return {};
    }
    const LONG left = std::clamp(
        overlay.cursor.x + gap + width <= area.right ? overlay.cursor.x + gap
                                                     : overlay.cursor.x - gap - width,
        area.left, area.right - width);
    const LONG below = overlay.cursor.y + gap;
    const LONG above = overlay.cursor.y - gap - height;
    LONG top = std::clamp(below + height <= area.bottom ? below : above,
                          area.top, area.bottom - height);
    RECT panel{left, top, left + width, top + height};
    RECT overlap{};
    if (!picking && !IsChoosing(overlay) && IntersectRect(&overlap, &panel, &overlay.toolbar)) {
        top = top < overlay.cursor.y ? below : above;
        OffsetRect(&panel, 0, top - panel.top);
        if (panel.top < area.top || panel.bottom > area.bottom ||
            IntersectRect(&overlap, &panel, &overlay.toolbar)) {
            return {};
        }
    }
    return {panel, area, cell, padding, monitor.scale};
}

std::array<wchar_t, 8> FormatRgb(std::uint32_t value) {
    std::array<wchar_t, 8> label{};
    std::swprintf(label.data(), label.size(), L"#%06X", static_cast<unsigned>(value & 0x00ffffffu));
    return label;
}

void DrawMagnifier(HDC dc, const Overlay& overlay, const MagnifierLayout& layout) {
    const RECT panel = layout.panel;
    const RECT monitor = layout.monitor;
    const LONG gridX = panel.left + layout.padding;
    const LONG gridY = panel.top + layout.padding;
    const auto stride = static_cast<std::size_t>(overlay.desktop.width);
    const auto pixelAt = [&](LONG x, LONG y) {
        x = std::clamp(x, monitor.left, monitor.right - 1);
        y = std::clamp(y, monitor.top, monitor.bottom - 1);
        return overlay.desktop.pixels[static_cast<std::size_t>(y) * stride + x];
    };
    FillColor(dc, panel, RGB(30, 37, 49));
    FrameColor(dc, panel, RGB(113, 173, 255));
    for (LONG row = 0; row < kMagnifierPixels; ++row) {
        for (LONG column = 0; column < kMagnifierPixels; ++column) {
            const auto value = pixelAt(overlay.cursor.x + column - kMagnifierPixels / 2,
                                       overlay.cursor.y + row - kMagnifierPixels / 2);
            const LONG x = gridX + column * layout.cell;
            const LONG y = gridY + row * layout.cell;
            FillColor(dc, {x, y, x + layout.cell, y + layout.cell},
                      RGB((value >> 16) & 0xffu, (value >> 8) & 0xffu, value & 0xffu));
        }
    }

    const LONG centerX = gridX + (kMagnifierPixels / 2) * layout.cell;
    const LONG centerY = gridY + (kMagnifierPixels / 2) * layout.cell;
    RECT center{centerX, centerY, centerX + layout.cell, centerY + layout.cell};
    FrameColor(dc, center, RGB(0, 0, 0));
    InflateRect(&center, -1, -1);
    FrameColor(dc, center, RGB(255, 255, 255));

    const auto label = FormatRgb(pixelAt(overlay.cursor.x, overlay.cursor.y));
    const LONG gap = Scaled(3, layout.scale);
    RECT text{panel.left, gridY + kMagnifierPixels * layout.cell + gap,
              panel.right, panel.bottom - gap};
    const bool picking = IsPickingColor(overlay);
    if (picking) text.bottom = text.top + Scaled(14, layout.scale);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    const HFONT font = CreateFontW(-Scaled(13, layout.scale), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                   DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                   DEFAULT_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    const HGDIOBJ oldFont = SelectObject(dc, font ? static_cast<HGDIOBJ>(font)
                                                  : GetStockObject(DEFAULT_GUI_FONT));
    DrawTextW(dc, label.data(), -1, &text, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    if (picking) {
        OffsetRect(&text, 0, Scaled(15, layout.scale));
        DrawTextW(dc, L"单击复制", -1, &text, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    SelectObject(dc, oldFont);
    if (font) {
        DeleteObject(font);
    }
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
        const RECT dimensions = DimensionsArea(overlay, area);
        if (!choosing && CanResizeSelection(overlay)) {
            InflateRect(&area, kHandleRadius + 1, kHandleRadius + 1);
        }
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
    const bool picking = IsPickingColor(overlay);
    PaintFrozenFrame(overlay, dirty, picking ? LocalDesktop(overlay) : visible);

    bool safeToDraw = true;
    if (!IsRectEmpty(&visible)) {
        RECT exposed{};
        if (!choosing && (overlay.annotationCount != 0 || overlay.drag == Drag::Annotation) &&
            IntersectRect(&exposed, &dirty, &overlay.selection)) {
            // Mosaic and highlighter read pixels already rendered within the selection.
            // Rebuild from the frozen frame so partial paints do not compound either tool.
            PaintFrozenFrame(overlay, visible, visible);
            const int saved = SaveDC(dc);
            bool drawn = false;
            if (saved) {
                const int clipped = IntersectClipRect(dc, visible.left, visible.top, visible.right, visible.bottom);
                drawn = clipped > NULLREGION && DrawAnnotations(dc, overlay, {}, true);
                if (drawn) {
                    DrawAnnotationGuide(dc, overlay);
                }
                RestoreDC(dc, saved);
            }
            if (!drawn) {
                safeToDraw = PatBlt(dc, visible.left, visible.top, visible.right - visible.left,
                                    visible.bottom - visible.top, BLACKNESS) != FALSE;
            }
        }
        FrameColor(dc, visible, RGB(113, 173, 255));
        DrawDimensions(dc, overlay, visible);
        if (!choosing && CanResizeSelection(overlay)) {
            DrawSelectionHandles(dc, visible);
        }
    }
    if (!picking && !IsRectEmpty(&overlay.toolbar) && !choosing && overlay.drag != Drag::Resize) {
        DrawToolbar(dc, overlay);
    }
    const MagnifierLayout magnifier = MagnifierAtCursor(overlay);
    RECT exposed{};
    if (IntersectRect(&exposed, &magnifier.panel, &dirty)) {
        DrawMagnifier(dc, overlay, magnifier);
    }
    if (IntersectRect(&exposed, &overlay.tip.bounds, &dirty)) {
        DrawToolbarTip(dc, overlay);
    }
    if (IntersectRect(&exposed, &overlay.palette.bounds, &dirty)) {
        DrawColorPalette(dc, overlay);
    }

    if (safeToDraw) {
        BitBlt(windowDc, dirty.left, dirty.top, dirty.right - dirty.left, dirty.bottom - dirty.top,
               dc, dirty.left, dirty.top, SRCCOPY);
    }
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
    const int clipped = IntersectClipRect(surface.dc, 0, 0, result.width, result.height);
    if (clipped <= NULLREGION ||
        !DrawAnnotations(surface.dc, overlay, {-overlay.selection.left, -overlay.selection.top}, false) ||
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

void RecordOutput(void (*record)(const Image&), const Image& image) noexcept {
    if (record && !image.Empty()) {
        try {
            record(image);
        } catch (...) {
            // The output already succeeded. History can be skipped under memory or I/O pressure.
        }
    }
}

struct ResetFinishing {
    bool& value;
    ~ResetFinishing() { value = false; }
};

void BeginRecording(Overlay& overlay, Action action) {
    if (!overlay.window || overlay.finishing || overlay.editingAnnotation ||
        overlay.drag != Drag::None || IsPickingColor(overlay) || !IsButtonEnabled(overlay, action)) {
        return;
    }

    const RECT region = ScreenSelection(overlay);
    if (action == Action::Video && !VideoOutputSize(region).cx) {
        ShowOverlayError(overlay, L"录屏选区太小或太窄。请调整选区，使缩放后的宽和高均不少于 64 像素。");
        return;
    }
    overlay.finishing = true;
    overlay.ignoreDoubleClick = true;
    const ResetFinishing reset{overlay.finishing};
    CloseColorPalette(overlay);
    SetToolbarTipTarget(overlay, -1);
    ShowWindow(overlay.window, SW_HIDE);
    DwmFlush();
    if (!overlay.window) {
        return;
    }

    bool started = false;
    try {
        started = action == Action::Video ? StartVideoCapture(overlay.owner, region)
                                          : StartGifCapture(overlay.owner, region);
    } catch (...) {
        // Restore the editor if setup fails before a recording session exists.
    }
    if (!overlay.window) {
        return;
    }
    if (started) {
        DestroyWindow(overlay.window);
        return;
    }

    ShowWindow(overlay.window, SW_SHOW);
    SetForegroundWindow(overlay.window);
    SetFocus(overlay.window);
    ShowOverlayError(overlay, action == Action::Video ? L"无法打开录屏面板，请重试。"
                                                      : L"无法开始 GIF 录制。请重试或调整选区。");
    if (overlay.window) {
        InvalidateRect(overlay.window, nullptr, FALSE);
    }
}

void Finish(Overlay& overlay, Action action) {
    if (overlay.finishing || overlay.editingAnnotation || IsRectEmpty(&overlay.selection) ||
        overlay.drag != Drag::None) {
        return;
    }
    overlay.finishing = true;
    SetToolbarTipTarget(overlay, -1);
    const ResetFinishing reset{overlay.finishing};

    Image result = ComposedSelection(overlay);
    if (result.Empty()) {
        ShowOverlayError(overlay, L"无法生成图片。请重试。");
        return;
    }

    bool success = false;
    Image pinRecord;
    if (action == Action::Copy) {
        success = CopyImageToClipboard(overlay.window, result);
    } else if (action == Action::Pin) {
        if (overlay.recordCapture && overlay.pinImage) {
            try {
                pinRecord = result;
            } catch (...) {
                // Pinning can still succeed without a history copy.
            }
        }
        success = overlay.pinImage && overlay.pinImage(std::move(result));
    } else if (action == Action::Save) {
        const auto saved = SaveImageWithDialog(overlay.window, result);
        if (saved == SaveDialogResult::Cancelled) {
            return;
        }
        success = saved == SaveDialogResult::Saved;
    }

    if (success) {
        lastCaptureRegion = ScreenSelection(overlay);
        RecordOutput(overlay.recordCapture, action == Action::Pin ? pinRecord : result);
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

void StopPickingColor(Overlay& overlay) {
    overlay.pickingColor = false;
    if (overlay.drag == Drag::ColorPick) {
        overlay.drag = Drag::None;
        if (GetCapture() == overlay.window) ReleaseCapture();
    }
    InvalidateRect(overlay.window, nullptr, FALSE);
}

void PickPixelColor(Overlay& overlay, POINT point) {
    const RECT bounds = LocalDesktop(overlay);
    if (overlay.finishing || !PtInRect(&bounds, point)) {
        return;
    }
    const auto offset = static_cast<std::size_t>(point.y) * overlay.desktop.width + point.x;
    const auto label = FormatRgb(overlay.desktop.pixels[offset]);
    overlay.finishing = true;
    const ResetFinishing reset{overlay.finishing};
    if (CopyTextToClipboard(overlay.window, label.data())) {
        if (overlay.pickingColor) {
            StopPickingColor(overlay);
        } else {
            DestroyWindow(overlay.window);
        }
    } else {
        ShowOverlayError(overlay, L"剪贴板暂时不可用。请再次点击像素或按 Enter 重试。");
    }
}

void RecordScrollOutput(const Image& image) {
    if (image.Empty()) {
        return;
    }
    const ScrollOutput completed = std::exchange(scrollOutput, ScrollOutput{});
    if (!IsRectEmpty(&completed.region)) {
        lastCaptureRegion = completed.region;
        RecordOutput(completed.recordCapture, image);
    }
}

void BeginScrollCapture(Overlay& overlay) {
    Image firstFrame = CropImage(overlay.desktop, overlay.selection);
    if (!ScrollStitcher::CanStart(firstFrame)) {
        ShowOverlayError(overlay, L"当前选区尺寸不适合滚动截图。请调整大小后按 Enter，或重新框选。");
        return;
    }

    const RECT region = ScreenSelection(overlay);
    const HWND owner = overlay.owner;
    const ScrollOutput previous = std::exchange(scrollOutput, ScrollOutput{region, overlay.recordCapture});
    if (!DestroyWindow(overlay.window)) {
        scrollOutput = previous;
        ShowOverlayError(overlay, L"无法关闭当前的截图选区。请重试。");
        return;
    }
    if (!StartScrollCapture(owner, region, std::move(firstFrame), RecordScrollOutput)) {
        scrollOutput = previous;
        MessageBoxW(owner, L"无法开始滚动截图。请先关闭正在进行的滚动截图，或重新框选。",
                    L"掠影", MB_OK | MB_ICONWARNING);
    }
}

void CommitAnnotation(Overlay& overlay, Annotation annotation) {
    overlay.annotations.resize(overlay.annotationCount);
    overlay.annotations.push_back(std::move(annotation));
    ++overlay.annotationCount;
}

unsigned NextStep(const Overlay& overlay) {
    return 1u + static_cast<unsigned>(std::count_if(overlay.annotations.begin(),
        overlay.annotations.begin() + static_cast<std::ptrdiff_t>(overlay.annotationCount),
        [](const Annotation& annotation) { return annotation.tool == Tool::Step; }));
}

class OverlayDialogScope {
public:
    explicit OverlayDialogScope(Overlay& overlay) : overlay_(overlay) {
        overlay_.editingAnnotation = true;
        SetToolbarHover(overlay_, -1);
        SetToolbarTipTarget(overlay_, -1);
        InvalidateRect(overlay_.window, nullptr, FALSE);
    }

    ~OverlayDialogScope() {
        overlay_.annotationDialog = nullptr;
        overlay_.editingAnnotation = false;
    }

    OverlayDialogScope(const OverlayDialogScope&) = delete;
    OverlayDialogScope& operator=(const OverlayDialogScope&) = delete;

private:
    Overlay& overlay_;
};

INT_PTR RunOverlayDialog(Overlay& overlay, DLGPROC procedure, LPARAM context, short width, short height) {
    const OverlayDialogScope modal(overlay);
    return RunModalDialog(overlay.window, procedure, context, width, height);
}

struct TextDialogContext {
    Overlay& overlay;
    std::array<wchar_t, 501> text{};
};

constexpr int kTextEntry = 100;

INT_PTR CALLBACK TextDialogProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_INITDIALOG) {
        auto& context = *reinterpret_cast<TextDialogContext*>(lParam);
        context.overlay.annotationDialog = dialog;
        SetWindowLongPtrW(dialog, DWLP_USER, lParam);
        SetWindowTextW(dialog, L"添加文字标注");
        const HWND edit = AddDialogControl(dialog, WS_EX_CLIENTEDGE, L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL,
                                           {8, 8, 232, 22}, kTextEntry);
        const HWND accept = AddDialogControl(dialog, 0, L"BUTTON", L"确定", WS_TABSTOP | BS_DEFPUSHBUTTON,
                                             {126, 30, 176, 45}, IDOK);
        const HWND cancel = AddDialogControl(dialog, 0, L"BUTTON", L"取消", WS_TABSTOP | BS_PUSHBUTTON,
                                             {182, 30, 232, 45}, IDCANCEL);
        if (!edit || !accept || !cancel) {
            EndDialog(dialog, -1);
            return TRUE;
        }
        SendMessageW(edit, EM_SETLIMITTEXT, context.text.size() - 1, 0);
        SendMessageW(dialog, DM_SETDEFID, IDOK, 0);
        SetFocus(edit);
        return FALSE;
    }
    if (message == WM_COMMAND) {
        switch (LOWORD(wParam)) {
        case IDOK: {
            auto& context = *reinterpret_cast<TextDialogContext*>(GetWindowLongPtrW(dialog, DWLP_USER));
            GetDlgItemTextW(dialog, kTextEntry, context.text.data(), static_cast<int>(context.text.size()));
            EndDialog(dialog, IDOK);
            return TRUE;
        }
        case IDCANCEL:
            EndDialog(dialog, IDCANCEL);
            return TRUE;
        }
    }
    if (message == WM_CLOSE) {
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    return FALSE;
}

void AddTextAnnotation(Overlay& overlay, Annotation annotation) {
    TextDialogContext context{overlay};
    const INT_PTR result = RunOverlayDialog(overlay, TextDialogProc, reinterpret_cast<LPARAM>(&context), 240, 53);
    if (!overlay.window || result == IDCANCEL) {
        return;
    }
    if (result == -1) {
        ShowOverlayError(overlay, L"无法打开文字输入窗口。请重试。");
        return;
    }
    if (result == IDOK && context.text[0] != L'\0') {
        annotation.to = annotation.from;
        annotation.text = context.text.data();
        CommitAnnotation(overlay, std::move(annotation));
    }
}

void RecognizeSelection(Overlay& overlay) {
    if (overlay.editingAnnotation || overlay.finishing ||
        overlay.drag != Drag::None || IsRectEmpty(&overlay.selection)) {
        return;
    }
    auto image = ComposedSelection(overlay);
    if (image.Empty()) {
        ShowOverlayError(overlay, L"无法生成用于文字识别的截图。");
        return;
    }
    const OverlayDialogScope modal(overlay);
    if (!ShowOcrDialog(overlay.window, std::make_shared<const Image>(std::move(image)),
                       L"截图文字识别", &overlay.annotationDialog) && overlay.window) {
        ShowOverlayError(overlay, L"无法打开文字识别窗口。");
    }
}

struct SizeDialogContext {
    Overlay& overlay;
    SIZE size{};
};

constexpr int kWidthEntry = 110;
constexpr int kHeightEntry = 111;
constexpr int kSizeHint = 112;

LONG ReadDimension(HWND dialog, int control, LONG maximum) {
    std::array<wchar_t, 11> text{};
    const int length = GetDlgItemTextW(dialog, control, text.data(), static_cast<int>(text.size()));
    std::int64_t value = 0;
    for (int index = 0; index < length; ++index) {
        const wchar_t digit = text[index];
        if (digit < L'0' || digit > L'9') {
            return 0;
        }
        value = value * 10 + (digit - L'0');
        if (value > maximum) {
            return 0;
        }
    }
    return static_cast<LONG>(value);
}

INT_PTR CALLBACK SizeDialogProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_INITDIALOG) {
        auto& context = *reinterpret_cast<SizeDialogContext*>(lParam);
        context.overlay.annotationDialog = dialog;
        SetWindowLongPtrW(dialog, DWLP_USER, lParam);
        SetWindowTextW(dialog, L"自定义截图尺寸");

        const HWND widthLabel = AddDialogControl(dialog, 0, L"STATIC", L"宽度(&W)：", 0,
                                                 {8, 11, 67, 23}, 0);
        const HWND width = AddDialogControl(dialog, WS_EX_CLIENTEDGE, L"EDIT", L"",
                                            WS_TABSTOP | ES_NUMBER | ES_AUTOHSCROLL,
                                            {68, 8, 206, 23}, kWidthEntry);
        const HWND heightLabel = AddDialogControl(dialog, 0, L"STATIC", L"高度(&H)：", 0,
                                                  {8, 32, 67, 44}, 0);
        const HWND height = AddDialogControl(dialog, WS_EX_CLIENTEDGE, L"EDIT", L"",
                                             WS_TABSTOP | ES_NUMBER | ES_AUTOHSCROLL,
                                             {68, 29, 206, 44}, kHeightEntry);
        wchar_t hint[80]{};
        std::swprintf(hint, std::size(hint), L"像素范围 1–%d × 1–%d",
                      context.overlay.desktop.width, context.overlay.desktop.height);
        const HWND hintLabel = AddDialogControl(dialog, 0, L"STATIC", hint, 0,
                                                {8, 51, 206, 63}, kSizeHint);
        const HWND accept = AddDialogControl(dialog, 0, L"BUTTON", L"确定", WS_TABSTOP | BS_DEFPUSHBUTTON,
                                             {102, 69, 152, 84}, IDOK);
        const HWND cancel = AddDialogControl(dialog, 0, L"BUTTON", L"取消", WS_TABSTOP | BS_PUSHBUTTON,
                                             {156, 69, 206, 84}, IDCANCEL);
        if (!widthLabel || !width || !heightLabel || !height || !hintLabel || !accept || !cancel) {
            EndDialog(dialog, -1);
            return TRUE;
        }
        SendMessageW(width, EM_SETLIMITTEXT, 10, 0);
        SendMessageW(height, EM_SETLIMITTEXT, 10, 0);
        SetDlgItemInt(dialog, kWidthEntry, static_cast<UINT>(std::min(800, context.overlay.desktop.width)), FALSE);
        SetDlgItemInt(dialog, kHeightEntry, static_cast<UINT>(std::min(600, context.overlay.desktop.height)), FALSE);
        SendMessageW(dialog, DM_SETDEFID, IDOK, 0);
        SetFocus(width);
        SendMessageW(width, EM_SETSEL, 0, -1);
        return FALSE;
    }
    if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(wParam) == IDCANCEL)) {
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    if (message == WM_COMMAND && LOWORD(wParam) == IDOK) {
        auto& context = *reinterpret_cast<SizeDialogContext*>(GetWindowLongPtrW(dialog, DWLP_USER));
        context.size = {ReadDimension(dialog, kWidthEntry, context.overlay.desktop.width),
                        ReadDimension(dialog, kHeightEntry, context.overlay.desktop.height)};
        if (context.size.cx && context.size.cy) {
            EndDialog(dialog, IDOK);
        } else {
            const int invalidEntry = context.size.cx ? kHeightEntry : kWidthEntry;
            const HWND edit = GetDlgItem(dialog, invalidEntry);
            wchar_t hint[80]{};
            std::swprintf(hint, std::size(hint), L"%ls须为 1–%d 像素的整数。",
                          invalidEntry == kWidthEntry ? L"宽度" : L"高度",
                          invalidEntry == kWidthEntry ? context.overlay.desktop.width : context.overlay.desktop.height);
            SetDlgItemTextW(dialog, kSizeHint, hint);
            SetFocus(edit);
            SendMessageW(edit, EM_SETSEL, 0, -1);
        }
        return TRUE;
    }
    return FALSE;
}

UINT_PTR CALLBACK ColorDialogProc(HWND dialog, UINT message, WPARAM, LPARAM lParam) {
    if (message == WM_INITDIALOG) {
        const auto* picker = reinterpret_cast<const CHOOSECOLORW*>(lParam);
        reinterpret_cast<Overlay*>(picker->lCustData)->annotationDialog = dialog;
    }
    return 0;
}

void ApplyColorChoice(Overlay& overlay, int choice) {
    const auto current = AnnotationColor(overlay);
    CloseColorPalette(overlay);
    if (!current || choice < 0 || choice >= kColorChoiceCount) {
        return;
    }
    auto& color = selectedColors[ColorSlot(overlay.tool)];
    if (choice != kCustomColor) {
        color = kPaletteColors[choice];
    } else {
        static auto customColors = [] {
            std::array<COLORREF, 16> colors{};
            colors.fill(RGB(255, 255, 255));
            return colors;
        }();
        CHOOSECOLORW picker{};
        picker.lStructSize = sizeof(picker);
        picker.hwndOwner = overlay.window;
        picker.rgbResult = *current;
        picker.lpCustColors = customColors.data();
        picker.Flags = CC_RGBINIT | CC_FULLOPEN | CC_ENABLEHOOK;
        picker.lCustData = reinterpret_cast<LPARAM>(&overlay);
        picker.lpfnHook = ColorDialogProc;
        SetToolbarHover(overlay, -1);
        SetToolbarTipTarget(overlay, -1);
        overlay.editingAnnotation = true;
        const BOOL accepted = ChooseColorW(&picker);
        overlay.annotationDialog = nullptr;
        overlay.editingAnnotation = false;
        if (accepted) {
            color = picker.rgbResult;
        }
    }
    if (overlay.window) {
        InvalidateRect(overlay.window, nullptr, FALSE);
    }
}

void SetSelection(Overlay& overlay, RECT selection) {
    if (EqualRect(&overlay.selection, &selection)) {
        return;
    }
    overlay.selection = selection;
    overlay.annotations.clear();
    overlay.annotationCount = 0;
    PlaceToolbar(overlay);
    UpdateToolbarHover(overlay, overlay.cursor);
}

void AcceptSelection(Overlay& overlay, RECT selection) {
    SetSelection(overlay, selection);
    if (IsRectEmpty(&selection)) {
        return;
    }
    if (overlay.mode == CaptureMode::GrantArea) {
        overlay.authorizedArea = ScreenSelection(overlay);
        DestroyWindow(overlay.window);
    } else if (overlay.mode == CaptureMode::AutoCopy) {
        Finish(overlay, Action::Copy);
    } else if (overlay.mode == CaptureMode::Ocr) {
        // Consume the mode before the modal result so later edits behave like a normal capture.
        overlay.mode = CaptureMode::Annotate;
        RecognizeSelection(overlay);
    } else if (overlay.mode == CaptureMode::Scroll) {
        BeginScrollCapture(overlay);
    } else if (overlay.mode == CaptureMode::Gif || overlay.mode == CaptureMode::Video) {
        const auto action = overlay.mode == CaptureMode::Video ? Action::Video : Action::Gif;
        overlay.mode = CaptureMode::Annotate;
        BeginRecording(overlay, action);
    }
}

void AcceptFixedPlacement(Overlay& overlay) {
    AcceptSelection(overlay, std::exchange(overlay.fixedPlacement, RECT{}));
}

bool MoveFixedPlacement(Overlay& overlay, POINT center) {
    const RECT current = overlay.fixedPlacement;
    const SIZE size{current.right - current.left, current.bottom - current.top};
    overlay.fixedPlacement = FixedSelectionAt(LocalDesktop(overlay), size, center);
    return !EqualRect(&current, &overlay.fixedPlacement);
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
    // Reframe the same frozen canvas. Marks, especially redactions, stay over their source pixels.
    overlay.selection = moved;
    PlaceToolbar(overlay);
    if (overlay.hoveredButton >= 0) {
        UpdateToolbarHover(overlay, overlay.cursor);
    }
}

void Perform(Overlay& overlay, Action action) {
    if (const auto tool = ToolForAction(action)) {
        overlay.tool = *tool;
    } else {
        switch (action) {
        case Action::Color:
            ToggleColorPalette(overlay);
            break;
        case Action::PickColor:
            CloseColorPalette(overlay);
            SetToolbarHover(overlay, -1);
            SetToolbarTipTarget(overlay, -1);
            overlay.pickingColor = true;
            overlay.ignoreDoubleClick = true;
            break;
        case Action::Magnifier:
            overlay.showMagnifier = !overlay.showMagnifier;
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
        case Action::Ocr:
            RecognizeSelection(overlay);
            break;
        case Action::Gif:
        case Action::Video:
            BeginRecording(overlay, action);
            break;
        case Action::Cancel:
            if (overlay.pickingColor) {
                StopPickingColor(overlay);
            } else {
                DestroyWindow(overlay.window);
            }
            break;
        default:
            break;
        }
    }
    if (overlay.window) {
        InvalidateRect(overlay.window, nullptr, FALSE);
    }
}

void MouseDown(Overlay& overlay, POINT point) {
    if (overlay.finishing || overlay.editingAnnotation || overlay.drag != Drag::None) {
        return;
    }
    overlay.pressedButton = ButtonAt(overlay, point);
    const int choice = ColorChoiceAt(overlay, point);
    const unsigned resizeEdges = ResizeEdgesAt(overlay, point);
    if (!IsRectEmpty(&overlay.palette.bounds) && choice < 0 &&
        (overlay.pressedButton < 0 || overlay.buttons[overlay.pressedButton] != Action::Color)) {
        CloseColorPalette(overlay);
        if (overlay.pressedButton < 0) {
            return;
        }
    }
    if (IsPickingColor(overlay)) {
        overlay.drag = Drag::ColorPick;
    } else if (IsPlacingFixedSelection(overlay)) {
        overlay.drag = Drag::Placement;
        MoveFixedPlacement(overlay, point);
    } else if (choice >= 0) {
        overlay.palette.pressed = choice;
        overlay.drag = Drag::Palette;
    } else if (overlay.pressedButton >= 0) {
        if (!IsButtonEnabled(overlay, overlay.buttons[overlay.pressedButton])) {
            overlay.pressedButton = -1;
            return;
        }
        overlay.drag = Drag::Toolbar;
    } else if (resizeEdges) {
        overlay.drag = Drag::Resize;
        overlay.resizeStart = overlay.selection;
        overlay.resizeEdges = resizeEdges;
    } else if (overlay.tool != Tool::Select && PtInRect(&overlay.selection, point)) {
        Annotation draft{};
        draft.tool = overlay.tool;
        draft.from = point;
        draft.to = point;
        draft.color = AnnotationColor(overlay);
        if (draft.tool == Tool::Pen || draft.tool == Tool::Highlight) {
            draft.points.push_back(point);
        } else if (draft.tool == Tool::Step) {
            draft.step = NextStep(overlay);
        } else if (draft.tool == Tool::Redact) {
            // Reserve before giving visual feedback for a redaction. Its commit will
            // not allocate, even when dropping a redo tail.
            overlay.annotations.reserve(overlay.annotationCount + 1);
        }
        overlay.draft = std::move(draft);
        overlay.drag = Drag::Annotation;
    } else if (overlay.mode != CaptureMode::Custom) {
        overlay.drag = Drag::Selection;
    } else {
        return;
    }
    overlay.dragStart = ClampPoint(point, LocalDesktop(overlay));
    overlay.dragEnd = overlay.dragStart;
    overlay.cursor = point;
    UpdateToolbarHover(overlay, point);
    SetCapture(overlay.window);
    InvalidateRect(overlay.window, nullptr, FALSE);
}

void MouseMove(Overlay& overlay, POINT point) {
    const RECT previousMagnifier = MagnifierAtCursor(overlay).panel;
    const RECT previous = MouseFeedbackArea(overlay);
    overlay.cursor = point;
    const RECT desktop = LocalDesktop(overlay);
    overlay.mouseInClient = PtInRect(&desktop, point);
    if (overlay.mouseInClient && !overlay.trackingMouseLeave) {
        TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, overlay.window, 0};
        overlay.trackingMouseLeave = TrackMouseEvent(&tracking) != FALSE;
    }
    UpdateToolbarHover(overlay, point);
    bool changedCanvas = false;
    if (IsPlacingFixedSelection(overlay) && !IsPickingColor(overlay)) {
        changedCanvas = MoveFixedPlacement(overlay, point);
    } else if (overlay.drag == Drag::Resize) {
        changedCanvas = ResizeSelection(overlay, point);
    } else if (overlay.drag == Drag::Selection) {
        overlay.dragEnd = ClampPoint(point, LocalDesktop(overlay));
        changedCanvas = true;
    } else if (overlay.drag == Drag::Annotation && overlay.draft.tool != Tool::Step) {
        overlay.dragEnd = ClampPoint(point, overlay.selection);
        if (overlay.dragEnd.x != overlay.draft.to.x || overlay.dragEnd.y != overlay.draft.to.y) {
            if (!overlay.draft.points.empty()) {
                overlay.draft.points.push_back(overlay.dragEnd);
            }
            overlay.draft.to = overlay.dragEnd;
            changedCanvas = true;
        }
    } else if (overlay.drag == Drag::None && IsRectEmpty(&overlay.selection)) {
        const RECT hovered = WindowAt(overlay, point);
        if (!EqualRect(&hovered, &overlay.hoveredWindow)) {
            overlay.hoveredWindow = hovered;
            changedCanvas = true;
        }
    }
    if (changedCanvas) {
        const RECT current = MouseFeedbackArea(overlay);
        RECT dirty{};
        if (UnionRect(&dirty, &previous, &current)) {
            InvalidateRect(overlay.window, &dirty, FALSE);
        }
    }
    const RECT magnifier = MagnifierAtCursor(overlay).panel;
    if (!IsRectEmpty(&previousMagnifier)) {
        InvalidateRect(overlay.window, &previousMagnifier, FALSE);
    }
    if (!IsRectEmpty(&magnifier)) {
        InvalidateRect(overlay.window, &magnifier, FALSE);
    }
}

void MouseUp(Overlay& overlay, POINT point) {
    MouseMove(overlay, point);
    const Drag drag = std::exchange(overlay.drag, Drag::None);
    const int button = std::exchange(overlay.pressedButton, -1);
    const int choice = std::exchange(overlay.palette.pressed, -1);
    if (GetCapture() == overlay.window) {
        ReleaseCapture();
    }

    if (drag == Drag::Toolbar && button >= 0 && ButtonAt(overlay, point) == button) {
        const Action action = overlay.buttons[button];
        if (IsButtonEnabled(overlay, action)) {
            Perform(overlay, action);
        }
        return;
    }
    if (drag == Drag::Palette) {
        if (choice >= 0 && ColorChoiceAt(overlay, point) == choice) {
            ApplyColorChoice(overlay, choice);
        }
        return;
    }
    if (drag == Drag::ColorPick) {
        PickPixelColor(overlay, point);
        return;
    }
    if (drag == Drag::Resize) {
        overlay.resizeEdges = 0;
        PlaceToolbar(overlay);
    } else if (drag == Drag::Placement) {
        AcceptFixedPlacement(overlay);
    } else if (drag == Drag::Selection) {
        const RECT selection = DragRectangle(overlay);
        if (!IsRectEmpty(&selection)) {
            AcceptSelection(overlay, selection);
        } else if (overlay.dragStart.x == overlay.dragEnd.x && overlay.dragStart.y == overlay.dragEnd.y &&
                   !PtInRect(&overlay.selection, point)) {
            AcceptSelection(overlay, WindowAt(overlay, point));
        }
    }
    if (drag == Drag::Annotation) {
        Annotation draft = std::move(overlay.draft);
        if (draft.tool == Tool::Text) {
            AddTextAnnotation(overlay, std::move(draft));
        } else if (draft.tool == Tool::Step || !draft.points.empty() ||
                   draft.from.x != draft.to.x || draft.from.y != draft.to.y) {
            CommitAnnotation(overlay, std::move(draft));
        }
    }
    if (overlay.window) {
        UpdateToolbarHover(overlay, point);
        InvalidateRect(overlay.window, nullptr, FALSE);
    }
}

bool HandleKey(Overlay& overlay, WPARAM key) {
    if (overlay.finishing || overlay.editingAnnotation) {
        return false;
    }
    if (!IsRectEmpty(&overlay.palette.bounds)) {
        if (key == VK_ESCAPE) {
            CloseColorPalette(overlay);
        } else if (overlay.drag == Drag::None) {
            const int focused = overlay.palette.focused;
            switch (key) {
            case VK_LEFT: FocusColorChoice(overlay, (focused + kColorChoiceCount - 1) % kColorChoiceCount); break;
            case VK_RIGHT: FocusColorChoice(overlay, (focused + 1) % kColorChoiceCount); break;
            case VK_RETURN:
            case VK_SPACE: ApplyColorChoice(overlay, focused); break;
            default: break;
            }
        }
        return true;
    }
    if (key == VK_ESCAPE) {
        Perform(overlay, Action::Cancel);
        return true;
    }
    if (overlay.drag != Drag::None) {
        return false;
    }
    if (overlay.mode == CaptureMode::GrantArea) {
        if (key == VK_SPACE) AcceptSelection(overlay, MonitorAt(overlay, overlay.cursor).bounds);
        return true;
    }
    if (IsPickingColor(overlay)) {
        if (key == VK_RETURN || key == VK_SPACE) {
            PickPixelColor(overlay, overlay.cursor);
            return true;
        }
        return false;
    }
    if (IsPlacingFixedSelection(overlay)) {
        const RECT placement = overlay.fixedPlacement;
        POINT center{placement.left + (placement.right - placement.left) / 2,
                     placement.top + (placement.bottom - placement.top) / 2};
        switch (key) {
        case VK_RETURN:
        case VK_SPACE:
            AcceptFixedPlacement(overlay);
            InvalidateRect(overlay.window, nullptr, FALSE);
            return true;
        case VK_LEFT: --center.x; break;
        case VK_RIGHT: ++center.x; break;
        case VK_UP: --center.y; break;
        case VK_DOWN: ++center.y; break;
        default: return false;
        }
        if (MoveFixedPlacement(overlay, center)) {
            InvalidateRect(overlay.window, nullptr, FALSE);
        }
        return true;
    }
    if (key == VK_RETURN) {
        if (overlay.mode == CaptureMode::Scroll && !IsRectEmpty(&overlay.selection)) {
            BeginScrollCapture(overlay);
        } else {
            Perform(overlay, Action::Copy);
        }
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
    case VK_SPACE:
        if (overlay.mode == CaptureMode::Custom) return false;
        AcceptSelection(overlay, MonitorAt(overlay, overlay.cursor).bounds);
        break;
    case 'M': Perform(overlay, Action::Magnifier); return true;
    case 'I': Perform(overlay, Action::PickColor); return true;
    case 'C': Perform(overlay, Action::Color); return true;
    case 'O': Perform(overlay, Action::Ocr); return true;
    case 'N': Perform(overlay, Action::Step); return true;
    case 'G': Perform(overlay, Action::Gif); return true;
    case 'V': Perform(overlay, Action::Video); return true;
    default: return false;
    }
    if (overlay.window) {
        InvalidateRect(overlay.window, nullptr, FALSE);
    }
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
        case WM_LBUTTONDOWN: {
            const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            overlay->ignoreDoubleClick = IsPickingColor(*overlay) ||
                (!IsRectEmpty(&overlay->palette.bounds) && ButtonAt(*overlay, point) < 0);
            MouseDown(*overlay, point);
            return 0;
        }
        case WM_MOUSEMOVE:
            MouseMove(*overlay, {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
            return 0;
        case WM_SETCURSOR: {
            if (LOWORD(lParam) != HTCLIENT) {
                break;
            }
            unsigned edges = 0;
            if (overlay->drag == Drag::Resize) {
                edges = overlay->resizeEdges;
            } else if (overlay->drag == Drag::None && !overlay->finishing && !overlay->editingAnnotation &&
                       IsRectEmpty(&overlay->palette.bounds)) {
                POINT point{};
                if (GetCursorPos(&point) && ScreenToClient(window, &point) && ButtonAt(*overlay, point) < 0) {
                    edges = ResizeEdgesAt(*overlay, point);
                }
            }
            if (const HCURSOR cursor = ResizeCursor(edges)) {
                SetCursor(cursor);
                return TRUE;
            }
            break;
        }
        case WM_TIMER:
            if (wParam == kToolbarTipTimer) {
                ShowToolbarTip(*overlay);
                return 0;
            }
            break;
        case WM_MOUSELEAVE: {
            const RECT previous = MagnifierAtCursor(*overlay).panel;
            overlay->mouseInClient = false;
            overlay->trackingMouseLeave = false;
            SetToolbarHover(*overlay, -1);
            SetToolbarTipTarget(*overlay, -1);
            if (!IsRectEmpty(&previous)) {
                InvalidateRect(window, &previous, FALSE);
            }
            return 0;
        }
        case WM_LBUTTONUP:
            MouseUp(*overlay, {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
            return 0;
        case WM_LBUTTONDBLCLK: {
            if (std::exchange(overlay->ignoreDoubleClick, false)) {
                return 0;
            }
            const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            if (!IsRectEmpty(&overlay->palette.bounds)) {
                MouseDown(*overlay, point);
            } else if (overlay->tool == Tool::Select && PtInRect(&overlay->selection, point) &&
                       ButtonAt(*overlay, point) < 0 && !ResizeEdgesAt(*overlay, point)) {
                Perform(*overlay, Action::Copy);
            } else if (overlay->tool != Tool::Text || ButtonAt(*overlay, point) >= 0 ||
                       !PtInRect(&overlay->selection, point)) {
                MouseDown(*overlay, point);
            }
            return 0;
        }
        case WM_RBUTTONUP:
            if (!IsRectEmpty(&overlay->palette.bounds)) {
                CloseColorPalette(*overlay);
            } else if (!overlay->finishing && !overlay->editingAnnotation) {
                Perform(*overlay, Action::Cancel);
            }
            return 0;
        case WM_KEYDOWN:
            SetToolbarTipTarget(*overlay, -1);
            if ((wParam == 'M' || wParam == 'I' || wParam == 'C' || wParam == 'O' || wParam == 'G' ||
                 wParam == VK_RETURN || wParam == VK_SPACE) &&
                (lParam & (1L << 30)) != 0) {
                return 0;
            }
            if (HandleKey(*overlay, wParam)) {
                return 0;
            }
            break;
        case WM_CAPTURECHANGED:
            if (overlay->drag != Drag::None) {
                if (overlay->drag == Drag::Resize) {
                    overlay->selection = overlay->resizeStart;
                    overlay->resizeEdges = 0;
                }
                overlay->drag = Drag::None;
                overlay->pressedButton = -1;
                overlay->palette.pressed = -1;
                overlay->draft = {};
                SetToolbarHover(*overlay, -1);
                SetToolbarTipTarget(*overlay, -1);
                InvalidateRect(window, nullptr, FALSE);
            }
            return 0;
        case WM_ACTIVATE:
            if (LOWORD(wParam) == WA_INACTIVE) {
                SetToolbarTipTarget(*overlay, -1);
                CloseColorPalette(*overlay);
            }
            break;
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
            KillTimer(window, kToolbarTipTimer);
            overlay->window = nullptr;
            activeOverlay.reset();
            if (overlay->areaChosen) overlay->areaChosen(overlay->authorizedArea);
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

bool ShowCaptureOverlay(HINSTANCE instance, HWND owner, bool (*pinImage)(Image),
                        CaptureMode mode, void (*recordCapture)(const Image&), bool showMagnifierInitially,
                        const ToolbarLayout& layout, void (*areaChosen)(RECT)) {
    if (mode == CaptureMode::GrantArea && (!areaChosen || activeOverlay)) return false;
    if (activeOverlay) {
        if (activeOverlay->annotationDialog) {
            SetForegroundWindow(activeOverlay->annotationDialog);
        } else if (activeOverlay->window && !activeOverlay->finishing) {
            SetForegroundWindow(activeOverlay->window);
        }
        return true;
    }
    try {
        static const GdiplusSession graphics;
        if (!graphics.Ready()) {
            return false;
        }
        auto overlay = std::make_shared<Overlay>(layout);
        overlay->owner = owner;
        overlay->pinImage = pinImage;
        overlay->recordCapture = recordCapture;
        overlay->areaChosen = mode == CaptureMode::GrantArea ? areaChosen : nullptr;
        overlay->mode = mode;
        overlay->showMagnifier = showMagnifierInitially || mode == CaptureMode::PickColor;
        overlay->desktop = CaptureDesktop(overlay->desktopBounds);
        if (overlay->desktop.Empty()) {
            return false;
        }
        RECT repeatSelection{};
        if (mode == CaptureMode::Repeat) {
            repeatSelection = lastCaptureRegion;
            if (!CanRepeatRegion(repeatSelection, overlay->desktopBounds)) {
                activeOverlay = overlay;
                ShowOverlayError(*overlay, L"上次截图区域无法完整截取。请重新框选。");
                activeOverlay.reset();
                return true;
            }
            OffsetRect(&repeatSelection, -overlay->desktopBounds.left, -overlay->desktopBounds.top);
        }
        if (!overlay->preview.Create(overlay->desktop.width, overlay->desktop.height) ||
            !RegisterOverlayClass(instance)) {
            return false;
        }
        if (mode != CaptureMode::Custom && mode != CaptureMode::PickColor) {
            EnumWindows(CollectWindow, reinterpret_cast<LPARAM>(overlay.get()));
        }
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
        if (mode == CaptureMode::Repeat) {
            overlay->mode = CaptureMode::Annotate;
            SetSelection(*overlay, repeatSelection);
            Finish(*overlay, Action::Copy);
            if (!overlay->window) {
                return true;
            }
        }
        ShowWindow(window, SW_SHOW);
        SetForegroundWindow(window);
        SetFocus(window);
        UpdateWindow(window);
        if (mode == CaptureMode::Custom) {
            SizeDialogContext context{*overlay};
            const INT_PTR result = RunOverlayDialog(*overlay, SizeDialogProc,
                                                     reinterpret_cast<LPARAM>(&context), 214, 91);
            if (result != IDOK || !overlay->window) {
                if (overlay->window) {
                    DestroyWindow(overlay->window);
                }
                return result != -1;
            }
            if (GetCursorPos(&cursor)) {
                overlay->cursor = {cursor.x - bounds.left, cursor.y - bounds.top};
            }
            overlay->fixedPlacement = FixedSelectionAt(LocalDesktop(*overlay), context.size, overlay->cursor);
            InvalidateRect(window, nullptr, FALSE);
        }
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

bool HasLastCaptureRegion() noexcept {
    return !IsRectEmpty(&lastCaptureRegion);
}

} // namespace glimpshot
