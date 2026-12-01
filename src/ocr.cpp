#include "ocr.h"

#include "image.h"

#if defined(_MSC_VER) && __has_include(<winrt/Windows.Media.Ocr.h>) && __has_include(<MemoryBuffer.h>)
#define GLIMPSHOT_HAS_WINDOWS_OCR 1
#include <MemoryBuffer.h>
#include <roapi.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Globalization.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Media.Ocr.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <string_view>
#include <utility>

#pragma comment(lib, "windowsapp.lib")
#endif

namespace glimpshot {

#if defined(GLIMPSHOT_HAS_WINDOWS_OCR)
namespace {

using winrt::Windows::Globalization::Language;
using winrt::Windows::Graphics::Imaging::BitmapAlphaMode;
using winrt::Windows::Graphics::Imaging::BitmapBufferAccessMode;
using winrt::Windows::Graphics::Imaging::BitmapPixelFormat;
using winrt::Windows::Graphics::Imaging::SoftwareBitmap;
using winrt::Windows::Media::Ocr::OcrEngine;

constexpr std::uint32_t kMaxOcrSide = 4096;

class RuntimeApartment {
public:
    explicit RuntimeApartment(bool allowUiThread) noexcept
        : status_(RoInitialize(RO_INIT_MULTITHREADED)) {
        if (allowUiThread && status_ == RPC_E_CHANGED_MODE) {
            status_ = RoInitialize(RO_INIT_SINGLETHREADED);
        }
    }

    RuntimeApartment(const RuntimeApartment&) = delete;
    RuntimeApartment& operator=(const RuntimeApartment&) = delete;
    ~RuntimeApartment() {
        if (SUCCEEDED(status_)) {
            RoUninitialize();
        }
    }

    HRESULT Status() const noexcept { return status_; }

private:
    HRESULT status_;
};

OcrStatus ErrorStatus(HRESULT error) noexcept {
    switch (error) {
    case REGDB_E_CLASSNOTREG:
    case CLASS_E_CLASSNOTAVAILABLE:
    case RO_E_METADATA_NAME_NOT_FOUND:
    case E_ACCESSDENIED:
    case E_NOTIMPL:
    case HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED):
    case HRESULT_FROM_WIN32(APPMODEL_ERROR_NO_PACKAGE):
        return OcrStatus::Unavailable;
    default:
        return OcrStatus::Failed;
    }
}

bool IsHanAt(std::wstring_view text, std::size_t index) noexcept {
    std::uint32_t codePoint = text[index];
    if (codePoint >= 0xd800 && codePoint <= 0xdbff && index + 1 < text.size()) {
        const std::uint32_t tail = text[index + 1];
        if (tail >= 0xdc00 && tail <= 0xdfff) {
            codePoint = 0x10000 + ((codePoint - 0xd800) << 10) + tail - 0xdc00;
        }
    }
    // Unified and compatibility ideographs, the iteration mark, and ideographic zero.
    constexpr std::pair<std::uint32_t, std::uint32_t> ranges[]{
        {0x3005, 0x3005}, {0x3007, 0x3007}, {0x3400, 0x4dbf}, {0x4e00, 0x9fff},
        {0xf900, 0xfa6d}, {0xfa70, 0xfad9}, {0x20000, 0x2a6df}, {0x2a700, 0x2b81d},
        {0x2b820, 0x2cead}, {0x2ceb0, 0x2ebe0}, {0x2ebf0, 0x2ee5d}, {0x2f800, 0x2fa1d},
        {0x30000, 0x3134a}, {0x31350, 0x33479},
    };
    return std::any_of(std::begin(ranges), std::end(ranges), [codePoint](const auto& range) {
        return codePoint >= range.first && codePoint <= range.second;
    });
}

void AppendRecognizedLine(std::wstring& output, std::wstring_view line, bool chinese) {
    if (!chinese) {
        output.append(line);
        return;
    }
    for (std::size_t index = 0; index < line.size(); ++index) {
        if (line[index] == L' ' && index > 0 && index + 1 < line.size()) {
            const auto tail = line[index - 1];
            const bool surrogate = index >= 2 && tail >= 0xdc00 && tail <= 0xdfff &&
                                   line[index - 2] >= 0xd800 && line[index - 2] <= 0xdbff;
            const std::size_t previous = surrogate ? index - 2 : index - 1;
            if (IsHanAt(line, previous) && IsHanAt(line, index + 1)) {
                continue;
            }
        }
        output += line[index];
    }
}

std::uint32_t OpaquePixel(std::uint32_t pixel) noexcept {
    const auto alpha = pixel >> 24;
    if (alpha == 255) {
        return pixel;
    }
    // Use a white background for transparent clipboard or pinned images.
    std::uint32_t opaque = 0xff000000u;
    for (const int shift : {0, 8, 16}) {
        const auto channel = (pixel >> shift) & 0xffu;
        opaque |= ((channel * alpha + 255 * (255 - alpha) + 127) / 255) << shift;
    }
    return opaque;
}

struct AxisSample {
    std::size_t start;
    std::size_t end;
    float weight;
};

AxisSample ScaleSample(int destination, int sourceSize, int targetSize) noexcept {
    const double center = (destination + 0.5) * sourceSize / targetSize - 0.5;
    const double position = std::clamp(center, 0.0, static_cast<double>(sourceSize - 1));
    const auto start = static_cast<std::size_t>(position);
    return {start, std::min(start + 1, static_cast<std::size_t>(sourceSize - 1)),
            static_cast<float>(position - static_cast<double>(start))};
}

std::uint32_t SamplePixel(const std::uint32_t* top, const std::uint32_t* bottom,
                          AxisSample column, float rowWeight) noexcept {
    const auto topLeft = OpaquePixel(top[column.start]);
    const auto topRight = OpaquePixel(top[column.end]);
    const auto bottomLeft = OpaquePixel(bottom[column.start]);
    const auto bottomRight = OpaquePixel(bottom[column.end]);
    std::uint32_t color = 0xff000000u;
    for (const int shift : {0, 8, 16}) {
        const auto channel = [shift](std::uint32_t pixel) {
            return static_cast<float>((pixel >> shift) & 0xffu);
        };
        const auto first = std::lerp(channel(topLeft), channel(topRight), column.weight);
        const auto last = std::lerp(channel(bottomLeft), channel(bottomRight), column.weight);
        color |= static_cast<std::uint32_t>(std::lerp(first, last, rowWeight) + 0.5f) << shift;
    }
    return color;
}

bool FillSoftwareBitmap(const Image& image, const SoftwareBitmap& bitmap, int width, int height) {
    const auto buffer = bitmap.LockBuffer(BitmapBufferAccessMode::Write);
    const auto plane = buffer.GetPlaneDescription(0);
    const auto reference = buffer.CreateReference();
    const auto access = reference.as<::Windows::Foundation::IMemoryBufferByteAccess>();
    BYTE* data{};
    UINT32 capacity{};
    winrt::check_hresult(access->GetBuffer(&data, &capacity));

    const auto rowBytes = static_cast<std::size_t>(width) * sizeof(std::uint32_t);
    if (!data || plane.StartIndex < 0 || plane.Width < width || plane.Height < height ||
        plane.Stride <= 0 || static_cast<std::size_t>(plane.Stride) < rowBytes ||
        (plane.Stride % alignof(std::uint32_t)) != 0) {
        return false;
    }
    const auto start = static_cast<std::size_t>(plane.StartIndex);
    const auto stride = static_cast<std::size_t>(plane.Stride);
    if (start + static_cast<std::uint64_t>(height - 1) * stride + rowBytes > capacity ||
        (reinterpret_cast<std::uintptr_t>(data + start) % alignof(std::uint32_t)) != 0) {
        return false;
    }

    const bool resize = width != image.width || height != image.height;
    std::vector<AxisSample> columns;
    if (resize) {
        columns.reserve(width);
        for (int x = 0; x < width; ++x) {
            columns.push_back(ScaleSample(x, image.width, width));
        }
    }
    const auto sourceStride = static_cast<std::size_t>(image.width);
    for (int y = 0; y < height; ++y) {
        auto* destination = reinterpret_cast<std::uint32_t*>(data + start + y * stride);
        if (!resize) {
            const auto* first = image.pixels.data() + y * sourceStride;
            std::transform(first, first + width, destination, OpaquePixel);
            continue;
        }
        const auto row = ScaleSample(y, image.height, height);
        const auto* top = image.pixels.data() + row.start * sourceStride;
        const auto* bottom = image.pixels.data() + row.end * sourceStride;
        for (int x = 0; x < width; ++x) {
            destination[x] = SamplePixel(top, bottom, columns[x], row.weight);
        }
    }
    return true;
}

}  // namespace
#endif

std::vector<OcrLanguage> AvailableOcrLanguages() {
#if defined(GLIMPSHOT_HAS_WINDOWS_OCR)
    const RuntimeApartment runtime(true);
    if (FAILED(runtime.Status())) {
        return {};
    }
    try {
        const auto installed = OcrEngine::AvailableRecognizerLanguages();
        std::vector<OcrLanguage> languages;
        languages.reserve(installed.Size());
        for (const auto& language : installed) {
            const auto tag = language.LanguageTag();
            const auto name = language.DisplayName();
            languages.push_back({std::wstring(tag.c_str(), tag.size()), std::wstring(name.c_str(), name.size())});
        }
        return languages;
    } catch (...) {
        return {};
    }
#else
    return {};
#endif
}

OcrResult RecognizeText(const Image& image, const std::wstring& languageTag) {
    if (image.Empty()) {
        return {OcrStatus::Failed, {}};
    }
#if defined(GLIMPSHOT_HAS_WINDOWS_OCR)
    const RuntimeApartment runtime(false);
    if (FAILED(runtime.Status())) {
        return {ErrorStatus(runtime.Status()), {}};
    }
    try {
        const auto installed = OcrEngine::AvailableRecognizerLanguages();
        if (installed.Size() == 0) {
            return {OcrStatus::NoLanguages, {}};
        }
        OcrEngine engine = nullptr;
        if (languageTag.empty()) {
            engine = OcrEngine::TryCreateFromUserProfileLanguages();
            if (!engine) {
                engine = OcrEngine::TryCreateFromLanguage(installed.GetAt(0));
            }
        } else {
            if (!Language::IsWellFormed(languageTag)) {
                return {OcrStatus::Failed, {}};
            }
            const Language language{languageTag};
            engine = OcrEngine::TryCreateFromLanguage(language);
        }
        if (!engine) {
            return {OcrStatus::NoLanguages, {}};
        }

        // Bound both the output buffer and work on very large or full-desktop images.
        const auto limit = static_cast<int>(std::min(OcrEngine::MaxImageDimension(), kMaxOcrSide));
        if (limit == 0) {
            return {OcrStatus::Unavailable, {}};
        }
        const int longestSide = std::max(image.width, image.height);
        const int numerator = std::min(limit, longestSide);
        const int width = std::max(1, static_cast<int>(static_cast<std::int64_t>(image.width) * numerator / longestSide));
        const int height = std::max(1, static_cast<int>(static_cast<std::int64_t>(image.height) * numerator / longestSide));
        const SoftwareBitmap bitmap(BitmapPixelFormat::Bgra8, width, height, BitmapAlphaMode::Ignore);
        if (!FillSoftwareBitmap(image, bitmap, width, height)) {
            return {OcrStatus::Failed, {}};
        }

        const auto recognized = engine.RecognizeAsync(bitmap).get();
        const auto engineTag = engine.RecognizerLanguage().LanguageTag();
        const std::wstring_view activeTag(engineTag.c_str(), engineTag.size());
        const bool chinese = activeTag == L"zh" || activeTag.starts_with(L"zh-");
        std::wstring text;
        for (const auto& line : recognized.Lines()) {
            const auto lineText = line.Text();
            if (lineText.empty()) {
                continue;
            }
            if (!text.empty()) {
                text += L"\r\n";
            }
            AppendRecognizedLine(text, std::wstring_view(lineText.c_str(), lineText.size()), chinese);
        }
        return text.empty() ? OcrResult{OcrStatus::NoText, {}} : OcrResult{OcrStatus::Success, std::move(text)};
    } catch (const winrt::hresult_error& error) {
        return {ErrorStatus(error.code()), {}};
    } catch (...) {
        return {OcrStatus::Failed, {}};
    }
#else
    (void)languageTag;
    return {OcrStatus::Unavailable, {}};
#endif
}

}  // namespace glimpshot
