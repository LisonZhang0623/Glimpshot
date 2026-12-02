#include "annotation.h"
#include "image.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>

namespace {

constexpr LONG kWidth = 80;
constexpr LONG kHeight = 64;
constexpr std::uint32_t kBackground = 0xff294663u;
constexpr COLORREF kCustomColor = RGB(29, 196, 151);
constexpr std::uint32_t kCustomPixel = 0x1dc497u;

class Canvas {
public:
    Canvas() {
        dc = CreateCompatibleDC(nullptr);
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(info.bmiHeader);
        info.bmiHeader.biWidth = kWidth;
        info.bmiHeader.biHeight = -kHeight;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        void* bits{};
        if (dc) bitmap_ = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (bitmap_) {
            old_ = SelectObject(dc, bitmap_);
            pixels = static_cast<std::uint32_t*>(bits);
        }
    }

    Canvas(const Canvas&) = delete;
    Canvas& operator=(const Canvas&) = delete;
    ~Canvas() {
        if (old_ && old_ != HGDI_ERROR) SelectObject(dc, old_);
        if (bitmap_) DeleteObject(bitmap_);
        if (dc) DeleteDC(dc);
    }

    bool Ready() const { return dc && pixels && old_ && old_ != HGDI_ERROR; }
    void Clear() {
        GdiFlush();
        std::fill_n(pixels, kWidth * kHeight, kBackground);
    }
    std::uint32_t Color(LONG x, LONG y) const { return pixels[y * kWidth + x] & 0xffffffu; }

    HDC dc{};
    std::uint32_t* pixels{};

private:
    HBITMAP bitmap_{};
    HGDIOBJ old_{};
};

bool Draw(Canvas& canvas, const glimpshot::Annotation& annotation, POINT offset = {}) {
    return glimpshot::DrawAnnotation(canvas.dc, annotation, offset) && GdiFlush();
}

bool CheckRedaction(Canvas& canvas, std::optional<COLORREF> color, std::uint32_t expected) {
    using namespace glimpshot;
    canvas.Clear();
    const Annotation redact{Tool::Redact, {22, 19}, {54, 45}, {}, {}, color};
    const int saved = SaveDC(canvas.dc);
    if (!saved) return false;
    IntersectClipRect(canvas.dc, 16, 12, 58, 45);
    const bool rendered = Draw(canvas, redact, {-8, -7});
    RestoreDC(canvas.dc, saved);
    if (!rendered) return false;

    for (LONG y = 12; y < 38; ++y) {
        for (LONG x = 16; x < 46; ++x) {
            if (canvas.Color(x, y) != expected) return false;
        }
    }
    return canvas.Color(15, 20) == (kBackground & 0xffffffu) &&
           canvas.Color(47, 20) == (kBackground & 0xffffffu);
}

bool CheckHighlight(Canvas& canvas, std::optional<COLORREF> color, std::uint32_t ink) {
    using namespace glimpshot;
    canvas.Clear();
    Annotation stroke{Tool::Highlight, {10, 30}, {62, 30}, {{10, 30}, {62, 30}}, {}, color};
    if (!Draw(canvas, stroke)) return false;
    const auto blended = canvas.Color(36, 30);
    const auto background = kBackground & 0xffffffu;
    if (blended == background || blended == ink || canvas.Color(1, 1) != background) return false;
    for (const int shift : {0, 8, 16}) {
        const int baseChannel = static_cast<int>((background >> shift) & 0xffu);
        const int inkChannel = static_cast<int>((ink >> shift) & 0xffu);
        const int blendedChannel = static_cast<int>((blended >> shift) & 0xffu);
        const int expected = (baseChannel * 159 + inkChannel * 96) / 255;
        if (blendedChannel < expected - 2 || blendedChannel > expected + 2) return false;
    }

    canvas.Clear();
    stroke.points.push_back({10, 30});
    if (!Draw(canvas, stroke) || canvas.Color(36, 30) != blended) return false;

    GdiFlush();
    std::fill_n(canvas.pixels, kWidth * kHeight, 0xff000000u);
    if (!Draw(canvas, stroke)) return false;
    return canvas.Color(36, 30) != blended;
}

bool CheckMosaic(Canvas& canvas) {
    using namespace glimpshot;
    canvas.Clear();
    for (LONG y = 16; y < 48; ++y) {
        for (LONG x = 16; x < 64; ++x) {
            canvas.pixels[y * kWidth + x] = 0xff000000u | ((x + y) % 2 ? 0xffffffu : 0u);
        }
    }
    const Annotation mosaic{Tool::Mosaic, {16, 16}, {64, 48}, {}, {}};
    return Draw(canvas, mosaic) && canvas.Color(18, 18) == canvas.Color(19, 18) &&
           canvas.Color(12, 12) == (kBackground & 0xffffffu);
}

bool CheckInkAndText(Canvas& canvas) {
    using namespace glimpshot;
    canvas.Clear();
    const Annotation pen{Tool::Pen, {8, 40}, {65, 40}, {{8, 40}, {33, 39}, {65, 40}}, {}};
    if (!Draw(canvas, pen) || canvas.Color(33, 39) == (kBackground & 0xffffffu)) return false;
    const Annotation text{Tool::Text, {8, 4}, {}, {}, L"掠影 A"};
    if (!Draw(canvas, text)) return false;
    for (LONG y = 4; y < 30; ++y) {
        for (LONG x = 8; x < kWidth; ++x) {
            if (canvas.Color(x, y) != (kBackground & 0xffffffu)) return true;
        }
    }
    return false;
}

bool CheckDefaultColors() {
    using namespace glimpshot;
    return DefaultAnnotationColor(Tool::Rectangle) == RGB(229, 51, 65) &&
           DefaultAnnotationColor(Tool::Arrow) == RGB(229, 51, 65) &&
           DefaultAnnotationColor(Tool::Pen) == RGB(229, 51, 65) &&
           DefaultAnnotationColor(Tool::Step) == RGB(229, 51, 65) &&
           DefaultAnnotationColor(Tool::Highlight) == RGB(255, 213, 57) &&
           DefaultAnnotationColor(Tool::Text) == RGB(255, 255, 255) &&
           DefaultAnnotationColor(Tool::Redact) == RGB(0, 0, 0) &&
           !DefaultAnnotationColor(Tool::Select) && !DefaultAnnotationColor(Tool::Mosaic);
}

bool CheckCustomInkAndText(Canvas& canvas) {
    using namespace glimpshot;
    canvas.Clear();
    const Annotation rectangle{Tool::Rectangle, {8, 7}, {55, 18}, {}, {}, kCustomColor};
    const Annotation arrow{Tool::Arrow, {8, 27}, {65, 27}, {}, {}, kCustomColor};
    const Annotation pen{Tool::Pen, {8, 40}, {65, 40}, {{8, 40}, {65, 40}}, {}, RGB(0, 0, 0)};
    if (!Draw(canvas, rectangle) || canvas.Color(25, 7) != kCustomPixel ||
        !Draw(canvas, arrow) || canvas.Color(35, 27) != kCustomPixel ||
        !Draw(canvas, pen) || canvas.Color(35, 40) != 0) {
        return false;
    }

    canvas.Clear();
    const Annotation text{Tool::Text, {8, 4}, {}, {}, L"掠影 M", kCustomColor};
    if (!Draw(canvas, text)) return false;
    for (LONG y = 4; y < 32; ++y) {
        for (LONG x = 8; x < kWidth; ++x) {
            if (canvas.Color(x, y) == kCustomPixel) return true;
        }
    }
    return false;
}

bool CheckStepNumbers(Canvas& canvas) {
    using namespace glimpshot;
    canvas.Clear();
    Annotation step{Tool::Step, {45, 26}, {}, {}, {}, kCustomColor, 1};
    if (!Draw(canvas, step, {-5, 4}) || canvas.Color(31, 30) != kCustomPixel ||
        canvas.Color(20, 8) != (kBackground & 0xffffffu)) {
        return false;
    }
    const std::vector<std::uint32_t> first(canvas.pixels, canvas.pixels + kWidth * kHeight);
    canvas.Clear();
    step.step = 2;
    return Draw(canvas, step, {-5, 4}) && canvas.Color(31, 30) == kCustomPixel &&
           !std::equal(first.begin(), first.end(), canvas.pixels);
}

bool CheckCrop() {
    using namespace glimpshot;
    const Image source{3, 2, {1, 2, 3, 4, 5, 6}};
    const Image clipped = CropImage(source, {-2, 0, 2, 3});
    return clipped.width == 2 && clipped.height == 2 &&
           clipped.pixels == std::vector<std::uint32_t>{1, 2, 4, 5} &&
           CropImage(source, {4, 0, 6, 2}).Empty();
}

bool Report(const char* name, bool ok) {
    std::printf("%s: %s\n", name, ok ? "passed" : "failed");
    return ok;
}

} // namespace

int main() {
    Canvas canvas;
    if (!canvas.Ready()) {
        std::puts("Cannot create the test canvas.");
        return 1;
    }
    bool ok = Report("Tool defaults preserve original colors", CheckDefaultColors());
    ok = Report("Opaque redaction clipped and translated", CheckRedaction(canvas, std::nullopt, 0)) && ok;
    ok = Report("Custom redaction fully replaces the original color",
                CheckRedaction(canvas, kCustomColor, kCustomPixel)) && ok;
    ok = Report("Highlighter is translucent and blends a stroke once",
                CheckHighlight(canvas, std::nullopt, 0xffd539u)) && ok;
    ok = Report("Custom highlighter blends the selected color once",
                CheckHighlight(canvas, kCustomColor, kCustomPixel)) && ok;
    ok = Report("Mosaic keeps output inside the selected area", CheckMosaic(canvas)) && ok;
    ok = Report("Freehand and Unicode text render", CheckInkAndText(canvas)) && ok;
    ok = Report("Custom shape, stroke, and text colors render", CheckCustomInkAndText(canvas)) && ok;
    ok = Report("Numbered steps keep their color and translated anchor", CheckStepNumbers(canvas)) && ok;
    ok = Report("Preview source cropping stays within the bitmap", CheckCrop()) && ok;
    return ok ? 0 : 1;
}
