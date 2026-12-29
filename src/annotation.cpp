#include "annotation.h"
#include "image.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cwchar>
#include <limits>
#include <span>

namespace glimpshot {
namespace {

constexpr COLORREF Ink = RGB(229, 51, 65);
constexpr COLORREF HighlightInk = RGB(255, 213, 57);
constexpr COLORREF TextInk = RGB(255, 255, 255);
constexpr COLORREF RedactInk = RGB(0, 0, 0);
constexpr int InkWidth = 3;
constexpr int HighlightWidth = 18;
constexpr BYTE HighlightOpacity = 96;
constexpr int MosaicCell = 12;

class GdiObject {
public:
    explicit GdiObject(HGDIOBJ handle) : handle_(handle) {}
    GdiObject(const GdiObject&) = delete;
    GdiObject& operator=(const GdiObject&) = delete;
    ~GdiObject() { if (handle_) DeleteObject(handle_); }

    HGDIOBJ Get() const { return handle_; }

private:
    HGDIOBJ handle_;
};

class SelectedObject {
public:
    SelectedObject(HDC dc, HGDIOBJ handle)
        : dc_(dc), previous_(handle ? SelectObject(dc, handle) : nullptr) {}
    SelectedObject(const SelectedObject&) = delete;
    SelectedObject& operator=(const SelectedObject&) = delete;
    ~SelectedObject() { if (*this) SelectObject(dc_, previous_); }

    explicit operator bool() const { return previous_ && previous_ != HGDI_ERROR; }

private:
    HDC dc_;
    HGDIOBJ previous_;
};

class DibSurface {
public:
    DibSurface(HDC target, int width, int height)
        : pixelCount(static_cast<std::size_t>(width) * height), dc(CreateCompatibleDC(target)) {
        if (!dc) {
            return;
        }
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        void* bits{};
        bitmap_ = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (bitmap_ && bits) {
            previous_ = SelectObject(dc, bitmap_);
            if (previous_ && previous_ != HGDI_ERROR) {
                pixels = static_cast<std::uint32_t*>(bits);
            }
        }
    }

    DibSurface(const DibSurface&) = delete;
    DibSurface& operator=(const DibSurface&) = delete;
    ~DibSurface() {
        if (pixels) SelectObject(dc, previous_);
        if (bitmap_) DeleteObject(bitmap_);
        if (dc) DeleteDC(dc);
    }

    const std::size_t pixelCount;
    const HDC dc;
    std::uint32_t* pixels{};

private:
    HBITMAP bitmap_{};
    HGDIOBJ previous_{};
};

LONG ClampedAdd(LONG value, LONG delta) {
    return static_cast<LONG>(std::clamp(static_cast<std::int64_t>(value) + delta,
                                       static_cast<std::int64_t>(std::numeric_limits<LONG>::min()),
                                       static_cast<std::int64_t>(std::numeric_limits<LONG>::max())));
}

RECT Bounds(POINT from, POINT to) {
    return {std::min(from.x, to.x), std::min(from.y, to.y),
            std::max(from.x, to.x), std::max(from.y, to.y)};
}

int ClipBounds(HDC target, RECT& rectangle) {
    RECT clip{};
    const int region = GetClipBox(target, &clip);
    if (region == ERROR) {
        return ERROR;
    }
    return IntersectRect(&rectangle, &rectangle, &clip) ? region : NULLREGION;
}

bool SurfaceSize(RECT rectangle, int& width, int& height) {
    constexpr auto maximumPixels = static_cast<std::int64_t>(
        std::numeric_limits<DWORD>::max() / sizeof(std::uint32_t));
    const auto horizontal = static_cast<std::int64_t>(rectangle.right) - rectangle.left;
    const auto vertical = static_cast<std::int64_t>(rectangle.bottom) - rectangle.top;
    if (horizontal <= 0 || vertical <= 0 || horizontal > std::numeric_limits<int>::max() ||
        vertical > std::numeric_limits<int>::max() ||
        horizontal * vertical > maximumPixels) {
        return false;
    }
    width = static_cast<int>(horizontal);
    height = static_cast<int>(vertical);
    return true;
}

HPEN InkPen(int width, COLORREF color) {
    const LOGBRUSH brush{BS_SOLID, color, 0};
    return ExtCreatePen(PS_GEOMETRIC | PS_SOLID | PS_ENDCAP_ROUND | PS_JOIN_ROUND,
                        static_cast<DWORD>(width), &brush, 0, nullptr);
}

bool DrawStrokeDot(HDC target, POINT point, int width, COLORREF color) {
    const GdiObject brush(CreateSolidBrush(color));
    const RECT bounds{ClampedAdd(point.x, -width / 2), ClampedAdd(point.y, -width / 2),
                      ClampedAdd(point.x, (width + 1) / 2), ClampedAdd(point.y, (width + 1) / 2)};
    if (width <= InkWidth) {
        return brush.Get() && FillRect(target, &bounds, static_cast<HBRUSH>(brush.Get())) != 0;
    }
    const SelectedObject useBrush(target, brush.Get());
    const SelectedObject usePen(target, GetStockObject(NULL_PEN));
    return useBrush && usePen &&
           Ellipse(target, bounds.left, bounds.top, bounds.right, bounds.bottom);
}

bool DrawStroke(HDC target, std::span<const POINT> points, int width, COLORREF color) {
    const auto first = points.front();
    if (std::all_of(points.begin(), points.end(), [first](POINT point) {
            return point.x == first.x && point.y == first.y;
        })) {
        return DrawStrokeDot(target, first, width, color);
    }
    if (points.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        return false;
    }
    const GdiObject pen(InkPen(width, color));
    const SelectedObject usePen(target, pen.Get());
    return usePen && Polyline(target, points.data(), static_cast<int>(points.size()));
}

bool DrawOutline(HDC target, RECT rectangle, COLORREF color) {
    if (IsRectEmpty(&rectangle)) {
        return true;
    }
    const GdiObject pen(InkPen(InkWidth, color));
    const SelectedObject usePen(target, pen.Get());
    const SelectedObject useBrush(target, GetStockObject(NULL_BRUSH));
    return usePen && useBrush &&
           Rectangle(target, rectangle.left, rectangle.top, rectangle.right, rectangle.bottom);
}

bool DrawArrow(HDC target, POINT from, POINT to, COLORREF color) {
    const double dx = static_cast<double>(to.x) - from.x;
    const double dy = static_cast<double>(to.y) - from.y;
    const double distance = std::hypot(dx, dy);
    if (distance == 0) {
        return true;
    }

    const std::array shaft{from, to};
    if (!DrawStroke(target, shaft, InkWidth, color)) {
        return false;
    }
    const double length = std::min(15.0, distance * 0.65);
    const double halfWidth = length * 0.4;
    const double directionX = dx / distance;
    const double directionY = dy / distance;
    const auto wing = [&](double side) {
        return POINT{
            ClampedAdd(to.x, std::lround(-length * directionX - side * halfWidth * directionY)),
            ClampedAdd(to.y, std::lround(-length * directionY + side * halfWidth * directionX))};
    };
    const std::array triangle{to, wing(1), wing(-1)};
    const GdiObject brush(CreateSolidBrush(color));
    const SelectedObject useBrush(target, brush.Get());
    const SelectedObject usePen(target, GetStockObject(NULL_PEN));
    return useBrush && usePen && Polygon(target, triangle.data(), static_cast<int>(triangle.size()));
}

bool DrawHighlight(HDC target, std::span<const POINT> points, COLORREF color) {
    const LONG radius = HighlightWidth / 2 + 1;
    RECT rectangle{points.front().x, points.front().y, points.front().x, points.front().y};
    for (const auto point : points) {
        rectangle.left = std::min(rectangle.left, point.x);
        rectangle.top = std::min(rectangle.top, point.y);
        rectangle.right = std::max(rectangle.right, point.x);
        rectangle.bottom = std::max(rectangle.bottom, point.y);
    }
    rectangle = {ClampedAdd(rectangle.left, -radius), ClampedAdd(rectangle.top, -radius),
                 ClampedAdd(rectangle.right, radius), ClampedAdd(rectangle.bottom, radius)};

    const int region = ClipBounds(target, rectangle);
    if (region == NULLREGION) {
        return true;
    }
    int width{}, height{};
    if (region == ERROR || !SurfaceSize(rectangle, width, height)) {
        return false;
    }
    const DibSurface mask(target, width, height);
    if (!mask.pixels || !SetWindowOrgEx(mask.dc, rectangle.left, rectangle.top, nullptr)) {
        return false;
    }
    std::fill_n(mask.pixels, mask.pixelCount, 0u);
    if (!DrawStroke(mask.dc, points, HighlightWidth, RGB(255, 255, 255)) || !GdiFlush() ||
        !SetWindowOrgEx(mask.dc, 0, 0, nullptr)) {
        return false;
    }
    // Render coverage first, then blend the entire stroke once.
    const std::uint32_t highlightPixel = 0xff000000u |
        (static_cast<std::uint32_t>(GetRValue(color)) << 16) |
        (static_cast<std::uint32_t>(GetGValue(color)) << 8) | GetBValue(color);
    for (std::size_t index = 0; index < mask.pixelCount; ++index) {
        mask.pixels[index] = (mask.pixels[index] & 0x00ffffffu) ? highlightPixel : 0u;
    }
    const BLENDFUNCTION blend{AC_SRC_OVER, 0, HighlightOpacity, AC_SRC_ALPHA};
    return AlphaBlend(target, rectangle.left, rectangle.top, width, height,
                      mask.dc, 0, 0, width, height, blend) != FALSE;
}

bool IsDarkColor(COLORREF color) {
    return 299 * GetRValue(color) + 587 * GetGValue(color) + 114 * GetBValue(color) < 128000;
}

bool DrawLabel(HDC target, POINT point, const std::wstring& text, COLORREF color) {
    if (text.empty()) {
        return true;
    }
    if (text.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        return false;
    }
    const GdiObject font(CreateFontW(-22, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                     DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                     ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI"));
    const SelectedObject useFont(target, font.Get());
    const int length = static_cast<int>(text.size());
    const COLORREF shadow = IsDarkColor(color) ? RGB(255, 255, 255) : RGB(23, 26, 32);
    return useFont && SetBkMode(target, TRANSPARENT) != 0 &&
           SetTextAlign(target, TA_LEFT | TA_TOP | TA_NOUPDATECP) != GDI_ERROR &&
           SetTextColor(target, shadow) != CLR_INVALID &&
           TextOutW(target, ClampedAdd(point.x, 1), ClampedAdd(point.y, 1), text.data(), length) &&
           SetTextColor(target, color) != CLR_INVALID &&
           TextOutW(target, point.x, point.y, text.data(), length);
}

bool DrawStep(HDC target, POINT center, unsigned step, COLORREF color) {
    if (!step) {
        return true;
    }
    wchar_t label[11]{};
    const int length = std::swprintf(label, std::size(label), L"%u", step);
    const GdiObject font(CreateFontW(-17, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                                    DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                    ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI"));
    const SelectedObject useFont(target, font.Get());
    SIZE extent{};
    if (length <= 0 || !useFont || !GetTextExtentPoint32W(target, label, length, &extent)) {
        return false;
    }

    const LONG radius = std::max(14L, (std::max(extent.cx, extent.cy) + 9) / 2);
    const GdiObject brush(CreateSolidBrush(color));
    const SelectedObject useBrush(target, brush.Get());
    const SelectedObject usePen(target, GetStockObject(NULL_PEN));
    const COLORREF text = IsDarkColor(color) ? RGB(255, 255, 255) : RGB(23, 26, 32);
    return useBrush && usePen &&
           Ellipse(target, ClampedAdd(center.x, -radius), ClampedAdd(center.y, -radius),
                   ClampedAdd(center.x, radius + 1), ClampedAdd(center.y, radius + 1)) &&
           SetBkMode(target, TRANSPARENT) != 0 &&
           SetTextAlign(target, TA_CENTER | TA_TOP | TA_NOUPDATECP) != GDI_ERROR &&
           SetTextColor(target, text) != CLR_INVALID &&
           TextOutW(target, center.x, ClampedAdd(center.y, -extent.cy / 2), label, length);
}

bool DrawMosaic(HDC target, RECT rectangle) {
    const int region = ClipBounds(target, rectangle);
    if (region == NULLREGION) {
        return true;
    }
    int width{}, height{};
    if (region == ERROR || !SurfaceSize(rectangle, width, height)) {
        return false;
    }
    const int sampleWidth = 1 + (width - 1) / MosaicCell;
    const int sampleHeight = 1 + (height - 1) / MosaicCell;
    const DibSurface sample(target, sampleWidth, sampleHeight);
    return sample.pixels && SetStretchBltMode(sample.dc, COLORONCOLOR) &&
           StretchBlt(sample.dc, 0, 0, sampleWidth, sampleHeight,
                      target, rectangle.left, rectangle.top, width, height, SRCCOPY) &&
           SetStretchBltMode(target, COLORONCOLOR) &&
           StretchBlt(target, rectangle.left, rectangle.top, width, height,
                      sample.dc, 0, 0, sampleWidth, sampleHeight, SRCCOPY);
}

bool DrawTool(HDC target, const Annotation& annotation) {
    const COLORREF color = annotation.color.value_or(DefaultAnnotationColor(annotation.tool).value_or(0));
    switch (annotation.tool) {
    case Tool::Select:
        return true;
    case Tool::Rectangle:
        return DrawOutline(target, Bounds(annotation.from, annotation.to), color);
    case Tool::Arrow:
        return DrawArrow(target, annotation.from, annotation.to, color);
    case Tool::Pen:
    case Tool::Highlight: {
        const std::array endpoints{annotation.from, annotation.to};
        const std::span<const POINT> points = annotation.points.empty()
            ? std::span<const POINT>(endpoints) : std::span<const POINT>(annotation.points);
        return annotation.tool == Tool::Pen
            ? DrawStroke(target, points, InkWidth, color) : DrawHighlight(target, points, color);
    }
    case Tool::Text:
        return DrawLabel(target, annotation.from, annotation.text, color);
    case Tool::Step:
        return DrawStep(target, annotation.from, annotation.step, color);
    case Tool::Mosaic:
        return DrawMosaic(target, Bounds(annotation.from, annotation.to));
    case Tool::Redact: {
        const RECT rectangle = Bounds(annotation.from, annotation.to);
        if (IsRectEmpty(&rectangle)) {
            return true;
        }
        return SetDCBrushColor(target, color) != CLR_INVALID &&
               FillRect(target, &rectangle, static_cast<HBRUSH>(GetStockObject(DC_BRUSH))) != 0;
    }
    }
    return false;
}

}  // namespace

std::optional<COLORREF> DefaultAnnotationColor(Tool tool) noexcept {
    switch (tool) {
    case Tool::Rectangle:
    case Tool::Arrow:
    case Tool::Pen:
    case Tool::Step:
        return Ink;
    case Tool::Highlight:
        return HighlightInk;
    case Tool::Text:
        return TextInk;
    case Tool::Redact:
        return RedactInk;
    case Tool::Select:
    case Tool::Mosaic:
        return std::nullopt;
    }
    return std::nullopt;
}

bool DrawAnnotation(HDC target, const Annotation& annotation, POINT offset) {
    if (!target) {
        return false;
    }
    const int state = SaveDC(target);
    if (!state) {
        return false;
    }
    const bool drawn = OffsetViewportOrgEx(target, offset.x, offset.y, nullptr) &&
                       SetROP2(target, R2_COPYPEN) != 0 && DrawTool(target, annotation);
    return RestoreDC(target, state) && drawn;
}

bool RenderAnnotations(Image& image, const std::vector<Annotation>& marks) {
    if (image.Empty() || marks.empty()) return false;
    DibSurface surface(nullptr, image.width, image.height);
    if (!surface.pixels) return false;
    std::copy(image.pixels.begin(), image.pixels.end(), surface.pixels);
    for (const auto& mark : marks) {
        if (!DrawAnnotation(surface.dc, mark, {})) return false;
    }
    if (!GdiFlush()) return false;
    std::transform(surface.pixels, surface.pixels + surface.pixelCount, image.pixels.begin(),
        [](std::uint32_t value) { return 0xff000000u | value; });
    return true;
}

}  // namespace glimpshot
