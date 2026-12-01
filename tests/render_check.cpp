#include "annotation.h"
#include "image.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>

namespace {

constexpr LONG kWidth = 80;
constexpr LONG kHeight = 64;
constexpr std::uint32_t kBackground = 0xff294663u;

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

bool CheckRedaction(Canvas& canvas) {
    using namespace glimpshot;
    canvas.Clear();
    const Annotation redact{Tool::Redact, {22, 19}, {54, 45}, {}, {}};
    const int saved = SaveDC(canvas.dc);
    if (!saved) return false;
    IntersectClipRect(canvas.dc, 16, 12, 58, 45);
    const bool rendered = Draw(canvas, redact, {-8, -7});
    RestoreDC(canvas.dc, saved);
    if (!rendered) return false;

    for (LONG y = 12; y < 38; ++y) {
        for (LONG x = 16; x < 46; ++x) {
            if (canvas.Color(x, y) != 0) return false;
        }
    }
    return canvas.Color(15, 20) == (kBackground & 0xffffffu) &&
           canvas.Color(47, 20) == (kBackground & 0xffffffu);
}

bool CheckHighlight(Canvas& canvas) {
    using namespace glimpshot;
    canvas.Clear();
    Annotation stroke{Tool::Highlight, {10, 30}, {62, 30}, {{10, 30}, {62, 30}}, {}};
    if (!Draw(canvas, stroke)) return false;
    const auto blended = canvas.Color(36, 30);
    const auto background = kBackground & 0xffffffu;
    if (blended == background || blended == 0xffff00u || canvas.Color(1, 1) != background) return false;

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
    bool ok = Report("Opaque redaction clipped and translated", CheckRedaction(canvas));
    ok = Report("Highlighter is translucent and blends a stroke once", CheckHighlight(canvas)) && ok;
    ok = Report("Mosaic keeps output inside the selected area", CheckMosaic(canvas)) && ok;
    ok = Report("Freehand and Unicode text render", CheckInkAndText(canvas)) && ok;
    ok = Report("Preview source cropping stays within the bitmap", CheckCrop()) && ok;
    return ok ? 0 : 1;
}
