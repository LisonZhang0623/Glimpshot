#include "image.h"

#include <wincodec.h>

#include <algorithm>
#include <bit>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <string>
#include <type_traits>

namespace glimpshot {
namespace {

constexpr std::uint32_t RedMask = 0x00ff0000;
constexpr std::uint32_t GreenMask = 0x0000ff00;
constexpr std::uint32_t BlueMask = 0x000000ff;
constexpr std::uint32_t AlphaMask = 0xff000000;

std::size_t PixelCount(int width, int height) noexcept {
    if (width <= 0 || height <= 0) {
        return 0;
    }
    const auto count = static_cast<std::uint64_t>(width) * height;
    // WIC and the DIB header express the image data size as a 32-bit byte count.
    return count <= std::numeric_limits<UINT>::max() / sizeof(std::uint32_t)
        ? static_cast<std::size_t>(count) : 0;
}

Image NewImage(int width, int height) {
    const auto count = PixelCount(width, height);
    Image image{width, height, {}};
    if (count == 0 || count > image.pixels.max_size()) {
        return {};
    }
    try {
        image.pixels.resize(count);
    } catch (const std::bad_alloc&) {
        return {};
    }
    return image;
}

BITMAPINFO BitmapInfo(int width, int height) noexcept {
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    return info;
}

template <typename Handle, typename Deleter>
auto OwnHandle(Handle handle, Deleter deleter) {
    return std::unique_ptr<std::remove_pointer_t<Handle>, Deleter>(handle, deleter);
}

using ClipboardMemory = decltype(OwnHandle(HGLOBAL{}, GlobalFree));

void ReleaseScreenDc(HDC dc) noexcept {
    ReleaseDC(nullptr, dc);
}

BOOL CALLBACK IncludeMonitor(HMONITOR, HDC, LPRECT monitor, LPARAM context) {
    auto& desktop = *reinterpret_cast<RECT*>(context);
    UnionRect(&desktop, &desktop, monitor);
    return TRUE;
}

template <typename T>
class ComPtr {
public:
    ComPtr() = default;
    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;
    ~ComPtr() {
        if (value_) {
            value_->Release();
        }
    }

    T* Get() const noexcept { return value_; }
    T* operator->() const noexcept { return value_; }
    T** Receive() noexcept { return &value_; }

private:
    T* value_{};
};

class ClipboardAccess {
public:
    explicit ClipboardAccess(HWND owner) noexcept
        : opened_(owner && OpenClipboard(owner)) {}
    ClipboardAccess(const ClipboardAccess&) = delete;
    ClipboardAccess& operator=(const ClipboardAccess&) = delete;
    ~ClipboardAccess() {
        if (opened_) {
            CloseClipboard();
        }
    }
    explicit operator bool() const noexcept { return opened_; }

private:
    bool opened_;
};

class LockedMemory {
public:
    explicit LockedMemory(HGLOBAL memory) noexcept
        : memory_(memory), bytes_(memory ? static_cast<BYTE*>(GlobalLock(memory)) : nullptr) {}
    LockedMemory(const LockedMemory&) = delete;
    LockedMemory& operator=(const LockedMemory&) = delete;
    ~LockedMemory() {
        if (bytes_) {
            GlobalUnlock(memory_);
        }
    }
    BYTE* Data() const noexcept { return bytes_; }
    std::size_t Size() const noexcept { return memory_ ? GlobalSize(memory_) : 0; }

private:
    HGLOBAL memory_;
    BYTE* bytes_;
};

bool CreateImagingFactory(ComPtr<IWICImagingFactory>& factory) {
    return SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                     IID_IWICImagingFactory,
                                     reinterpret_cast<void**>(factory.Receive())));
}

struct ColorMasks {
    std::uint32_t red;
    std::uint32_t green;
    std::uint32_t blue;
    std::uint32_t alpha;
};

bool IsContiguous(std::uint32_t mask) noexcept {
    if (!mask) {
        return true;
    }
    mask >>= std::countr_zero(mask);
    return (mask & (mask + 1)) == 0;
}

bool ValidMasks(const ColorMasks& masks, int bits) noexcept {
    const auto colors = masks.red | masks.green | masks.blue | masks.alpha;
    return masks.red && masks.green && masks.blue && (bits == 32 || colors <= 0xffff) &&
           !(masks.red & (masks.green | masks.blue | masks.alpha)) &&
           !(masks.green & (masks.blue | masks.alpha)) && !(masks.blue & masks.alpha) &&
           IsContiguous(masks.red) && IsContiguous(masks.green) &&
           IsContiguous(masks.blue) && IsContiguous(masks.alpha);
}

std::uint32_t ReadChannel(std::uint32_t pixel, std::uint32_t mask) noexcept {
    const auto shift = std::countr_zero(mask);
    const auto maximum = mask >> shift;
    const auto component = (pixel & mask) >> shift;
    return static_cast<std::uint32_t>((static_cast<std::uint64_t>(component) * 255 + maximum / 2) /
                                      maximum);
}

Image ReadDib(HGLOBAL handle) {
    const LockedMemory memory(handle);
    const BYTE* const data = memory.Data();
    const auto size = memory.Size();
    if (!data || size < sizeof(BITMAPINFOHEADER)) {
        return {};
    }

    BITMAPINFOHEADER header{};
    std::memcpy(&header, data, sizeof(header));
    if (header.biSize < sizeof(header) || header.biSize > size || header.biPlanes != 1 ||
        header.biWidth <= 0 || header.biHeight == 0 ||
        header.biHeight == std::numeric_limits<LONG>::min()) {
        return {};
    }

    const auto bits = header.biBitCount;
    const bool bitfields = header.biCompression == BI_BITFIELDS;
    if ((!bitfields && header.biCompression != BI_RGB) ||
        (bits != 16 && bits != 24 && bits != 32) || (bitfields && bits == 24)) {
        return {};
    }

    std::size_t offset = header.biSize;
    ColorMasks masks = bits == 16 ? ColorMasks{0x7c00, 0x03e0, 0x001f, 0}
                                 : ColorMasks{RedMask, GreenMask, BlueMask, 0};
    if (bitfields) {
        constexpr std::size_t rgbMasksEnd = sizeof(header) + 3 * sizeof(DWORD);
        constexpr std::size_t alphaMaskEnd = rgbMasksEnd + sizeof(DWORD);
        if (header.biSize == sizeof(header) && size >= rgbMasksEnd) {
            offset = rgbMasksEnd;
        } else if (header.biSize < rgbMasksEnd) {
            return {};
        }
        std::memcpy(&masks, data + sizeof(header), 3 * sizeof(DWORD));
        if (header.biSize >= alphaMaskEnd) {
            std::memcpy(&masks.alpha, data + rgbMasksEnd, sizeof(DWORD));
        }
        if (!ValidMasks(masks, bits)) {
            return {};
        }
    }

    if (header.biClrUsed > (size - offset) / sizeof(RGBQUAD)) {
        return {};
    }
    offset += static_cast<std::size_t>(header.biClrUsed) * sizeof(RGBQUAD);
    const int width = header.biWidth;
    const int height = header.biHeight < 0 ? -header.biHeight : header.biHeight;
    if (!PixelCount(width, height)) {
        return {};
    }
    const auto stride = (static_cast<std::size_t>(width) * (bits / 8) + 3) & ~std::size_t{3};
    if (static_cast<std::size_t>(height) > (size - offset) / stride) {
        return {};
    }

    Image image = NewImage(width, height);
    if (image.Empty()) {
        return {};
    }
    const bool byteChannels = masks.red == RedMask && masks.green == GreenMask &&
                              masks.blue == BlueMask && (masks.alpha == 0 || masks.alpha == AlphaMask);
    for (int y = 0; y < height; ++y) {
        const int row = header.biHeight < 0 ? y : height - y - 1;
        const BYTE* source = data + offset + static_cast<std::size_t>(row) * stride;
        auto* destination = image.pixels.data() + static_cast<std::size_t>(y) * width;
        for (int x = 0; x < width; ++x) {
            std::uint32_t pixel{};
            std::memcpy(&pixel, source, bits / 8);
            if (byteChannels) {
                destination[x] = masks.alpha ? pixel : pixel | AlphaMask;
            } else {
                const auto alpha = masks.alpha ? ReadChannel(pixel, masks.alpha) : 255;
                destination[x] = (alpha << 24) | (ReadChannel(pixel, masks.red) << 16) |
                                 (ReadChannel(pixel, masks.green) << 8) | ReadChannel(pixel, masks.blue);
            }
            source += bits / 8;
        }
    }
    return image;
}

Image ReadBitmap(HBITMAP bitmap) {
    BITMAP description{};
    const auto descriptionSize = static_cast<int>(sizeof(description));
    if (!bitmap || GetObjectW(bitmap, descriptionSize, &description) != descriptionSize) {
        return {};
    }
    Image image = NewImage(description.bmWidth, description.bmHeight);
    const auto screen = OwnHandle(GetDC(nullptr), ReleaseScreenDc);
    if (image.Empty() || !screen) {
        return {};
    }
    auto info = BitmapInfo(image.width, image.height);
    if (GetDIBits(screen.get(), bitmap, 0, image.height, image.pixels.data(), &info,
                  DIB_RGB_COLORS) != image.height) {
        return {};
    }
    for (auto& pixel : image.pixels) {
        pixel |= AlphaMask;
    }
    return image;
}

Image ReadPng(HGLOBAL handle) {
    const LockedMemory memory(handle);
    auto size = memory.Size();
    if (!memory.Data() || size == 0 || size > std::numeric_limits<DWORD>::max()) {
        return {};
    }
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> converter;
    GUID format{};
    UINT width{}, height{};
    if (!CreateImagingFactory(factory) || FAILED(factory->CreateStream(stream.Receive())) ||
        FAILED(stream->InitializeFromMemory(memory.Data(), static_cast<DWORD>(size))) ||
        FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand,
                                               decoder.Receive())) ||
        FAILED(decoder->GetContainerFormat(&format)) || !IsEqualGUID(format, GUID_ContainerFormatPng) ||
        FAILED(decoder->GetFrame(0, frame.Receive())) || FAILED(frame->GetSize(&width, &height)) ||
        width > static_cast<UINT>(std::numeric_limits<int>::max()) ||
        height > static_cast<UINT>(std::numeric_limits<int>::max())) {
        return {};
    }
    Image image = NewImage(static_cast<int>(width), static_cast<int>(height));
    if (image.Empty() || FAILED(factory->CreateFormatConverter(converter.Receive())) ||
        FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                                     nullptr, 0, WICBitmapPaletteTypeCustom)) ||
        FAILED(converter->CopyPixels(nullptr, static_cast<UINT>(width * sizeof(std::uint32_t)),
                                     static_cast<UINT>(image.pixels.size() * sizeof(std::uint32_t)),
                                     reinterpret_cast<BYTE*>(image.pixels.data())))) {
        return {};
    }
    return image;
}

bool EncodePng(IWICImagingFactory* factory, IStream* stream, const Image& image) {
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    return SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.Receive())) &&
           SUCCEEDED(encoder->Initialize(stream, WICBitmapEncoderNoCache)) &&
           SUCCEEDED(encoder->CreateNewFrame(frame.Receive(), nullptr)) &&
           SUCCEEDED(frame->Initialize(nullptr)) && SUCCEEDED(frame->SetSize(image.width, image.height)) &&
           SUCCEEDED(frame->SetPixelFormat(&format)) && IsEqualGUID(format, GUID_WICPixelFormat32bppBGRA) &&
           SUCCEEDED(frame->WritePixels(image.height,
                                        static_cast<UINT>(image.width * sizeof(std::uint32_t)),
                                        static_cast<UINT>(image.pixels.size() * sizeof(std::uint32_t)),
                                        const_cast<BYTE*>(reinterpret_cast<const BYTE*>(image.pixels.data())))) &&
           SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
}

bool WritePng(const Image& image, const wchar_t* path) {
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICStream> stream;
    return CreateImagingFactory(factory) && SUCCEEDED(factory->CreateStream(stream.Receive())) &&
           SUCCEEDED(stream->InitializeFromFilename(path, GENERIC_WRITE)) &&
           EncodePng(factory.Get(), stream.Get(), image);
}

ClipboardMemory MakeClipboardPng(const Image& image) {
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IStream> stream;
    STATSTG stats{};
    if (!CreateImagingFactory(factory) || FAILED(CreateStreamOnHGlobal(nullptr, TRUE, stream.Receive())) ||
        !EncodePng(factory.Get(), stream.Get(), image) || FAILED(stream->Stat(&stats, STATFLAG_NONAME)) ||
        stats.cbSize.QuadPart == 0 || stats.cbSize.QuadPart > std::numeric_limits<ULONG>::max() ||
        FAILED(stream->Seek(LARGE_INTEGER{}, STREAM_SEEK_SET, nullptr))) {
        return {nullptr, GlobalFree};
    }
    const auto size = static_cast<ULONG>(stats.cbSize.QuadPart);
    auto memory = OwnHandle(GlobalAlloc(GMEM_MOVEABLE, size), GlobalFree);
    const LockedMemory locked(memory.get());
    ULONG read{};
    if (!locked.Data() || FAILED(stream->Read(locked.Data(), size, &read)) || read != size) {
        return {nullptr, GlobalFree};
    }
    return memory;
}

ClipboardMemory MakeDibV5(const Image& image) {
    const auto bytes = image.pixels.size() * sizeof(std::uint32_t);
    if (bytes > std::numeric_limits<std::size_t>::max() - sizeof(BITMAPV5HEADER)) {
        return {nullptr, GlobalFree};
    }
    auto memory = OwnHandle(GlobalAlloc(GMEM_MOVEABLE, sizeof(BITMAPV5HEADER) + bytes), GlobalFree);
    const LockedMemory locked(memory.get());
    if (!locked.Data()) {
        return {nullptr, GlobalFree};
    }
    BITMAPV5HEADER header{};
    header.bV5Size = sizeof(header);
    header.bV5Width = image.width;
    header.bV5Height = -image.height;
    header.bV5Planes = 1;
    header.bV5BitCount = 32;
    header.bV5Compression = BI_BITFIELDS;
    header.bV5SizeImage = static_cast<DWORD>(bytes);
    header.bV5RedMask = RedMask;
    header.bV5GreenMask = GreenMask;
    header.bV5BlueMask = BlueMask;
    header.bV5AlphaMask = AlphaMask;
    header.bV5CSType = 0x73524742;  // LCS_sRGB
    header.bV5Intent = LCS_GM_IMAGES;
    std::memcpy(locked.Data(), &header, sizeof(header));
    std::memcpy(locked.Data() + sizeof(header), image.pixels.data(), bytes);
    return memory;
}

ClipboardMemory MakeLegacyDib(const Image& image) {
    constexpr std::size_t bytesPerPixel = 3;
    const auto stride = (static_cast<std::size_t>(image.width) * bytesPerPixel + 3) & ~std::size_t{3};
    const auto bytes = stride * image.height;
    if (bytes > std::numeric_limits<std::size_t>::max() - sizeof(BITMAPINFOHEADER)) {
        return {nullptr, GlobalFree};
    }
    auto memory = OwnHandle(GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(BITMAPINFOHEADER) + bytes),
                            GlobalFree);
    const LockedMemory locked(memory.get());
    if (!locked.Data()) {
        return {nullptr, GlobalFree};
    }
    BITMAPINFOHEADER header{};
    header.biSize = sizeof(header);
    header.biWidth = image.width;
    header.biHeight = image.height;
    header.biPlanes = 1;
    header.biBitCount = 24;
    header.biCompression = BI_RGB;
    header.biSizeImage = static_cast<DWORD>(bytes);
    std::memcpy(locked.Data(), &header, sizeof(header));
    for (int y = 0; y < image.height; ++y) {
        const auto* source = image.pixels.data() + static_cast<std::size_t>(image.height - y - 1) * image.width;
        auto* destination = locked.Data() + sizeof(header) + static_cast<std::size_t>(y) * stride;
        for (int x = 0; x < image.width; ++x) {
            std::memcpy(destination + static_cast<std::size_t>(x) * bytesPerPixel, source + x, bytesPerPixel);
        }
    }
    return memory;
}

bool PublishClipboardFormat(UINT format, ClipboardMemory& memory) {
    if (!format || !memory || !SetClipboardData(format, memory.get())) {
        return false;
    }
    memory.release();  // SetClipboardData transfers the allocation to the system.
    return true;
}

}  // namespace

bool Image::Empty() const noexcept {
    return pixels.empty() || pixels.size() != PixelCount(width, height);
}

namespace {
void DrawScreenPointer(HDC dc, RECT region, int width, int height) {
    CURSORINFO cursor{};
    cursor.cbSize = sizeof(cursor);
    if (!GetCursorInfo(&cursor) || !(cursor.flags & CURSOR_SHOWING) ||
        !PtInRect(&region, cursor.ptScreenPos)) return;
    ICONINFO icon{};
    if (!GetIconInfo(cursor.hCursor, &icon)) return;
    const auto mask = OwnHandle(icon.hbmMask, DeleteObject);
    const auto color = OwnHandle(icon.hbmColor, DeleteObject);
    BITMAP bitmap{};
    if (!GetObjectW(color ? color.get() : mask.get(), sizeof(bitmap), &bitmap)) return;
    const auto x = [&](LONG value) { return MulDiv(value, width, region.right - region.left); };
    const auto y = [&](LONG value) { return MulDiv(value, height, region.bottom - region.top); };
    DrawIconEx(dc, x(cursor.ptScreenPos.x - region.left - static_cast<LONG>(icon.xHotspot)),
               y(cursor.ptScreenPos.y - region.top - static_cast<LONG>(icon.yHotspot)), cursor.hCursor,
               std::max(1, x(bitmap.bmWidth)), std::max(1, y(color ? bitmap.bmHeight : bitmap.bmHeight / 2)),
               0, nullptr, DI_NORMAL);
}

Image CaptureScreenPixels(RECT region, SIZE outputSize = {}, bool includePointer = false) {
    const auto width = static_cast<std::int64_t>(region.right) - region.left;
    const auto height = static_cast<std::int64_t>(region.bottom) - region.top;
    if (width <= 0 || height <= 0 || width > std::numeric_limits<int>::max() ||
        height > std::numeric_limits<int>::max()) {
        return {};
    }
    const auto sourceWidth = static_cast<int>(width);
    const auto sourceHeight = static_cast<int>(height);
    const auto pixelWidth = outputSize.cx ? static_cast<int>(outputSize.cx) : sourceWidth;
    const auto pixelHeight = outputSize.cy ? static_cast<int>(outputSize.cy) : sourceHeight;
    if (!PixelCount(pixelWidth, pixelHeight)) return {};
    const auto screen = OwnHandle(GetDC(nullptr), ReleaseScreenDc);
    if (!screen) {
        return {};
    }
    const auto memory = OwnHandle(CreateCompatibleDC(screen.get()), DeleteDC);
    const auto info = BitmapInfo(pixelWidth, pixelHeight);
    void* bits{};
    const auto bitmap = OwnHandle(CreateDIBSection(screen.get(), &info, DIB_RGB_COLORS, &bits, nullptr, 0),
                                  DeleteObject);
    if (!memory || !bitmap || !bits) {
        return {};
    }
    const HGDIOBJ previous = SelectObject(memory.get(), bitmap.get());
    if (!previous || previous == HGDI_ERROR) {
        return {};
    }
    BOOL drawn;
    if (pixelWidth == sourceWidth && pixelHeight == sourceHeight) {
        drawn = BitBlt(memory.get(), 0, 0, pixelWidth, pixelHeight, screen.get(),
                       region.left, region.top, SRCCOPY | CAPTUREBLT);
    } else {
        drawn = SetStretchBltMode(memory.get(), HALFTONE) && SetBrushOrgEx(memory.get(), 0, 0, nullptr) &&
            StretchBlt(memory.get(), 0, 0, pixelWidth, pixelHeight, screen.get(),
                       region.left, region.top, sourceWidth, sourceHeight, SRCCOPY | CAPTUREBLT);
    }
    if (drawn && includePointer) DrawScreenPointer(memory.get(), region, pixelWidth, pixelHeight);
    const bool captured = drawn && GdiFlush();
    SelectObject(memory.get(), previous);
    if (!captured) {
        return {};
    }

    Image image = NewImage(pixelWidth, pixelHeight);
    if (!image.Empty()) {
        const auto* source = static_cast<const std::uint32_t*>(bits);
        std::transform(source, source + image.pixels.size(), image.pixels.begin(),
                       [](std::uint32_t pixel) { return pixel | AlphaMask; });
    }
    return image;
}
} // namespace

Image CaptureDesktop(RECT& bounds) {
    bounds = {};
    RECT desktop{};
    if (!EnumDisplayMonitors(nullptr, nullptr, IncludeMonitor, reinterpret_cast<LPARAM>(&desktop))) return {};
    Image image = CaptureScreenPixels(desktop);
    if (!image.Empty()) bounds = desktop;
    return image;
}

Image CaptureScreenRegion(RECT region) {
    return CaptureScreenRegion(region, {});
}

Image CaptureScreenRegion(RECT region, SIZE outputSize, bool includePointer) {
    RECT desktop{}, clipped{};
    if (!EnumDisplayMonitors(nullptr, nullptr, IncludeMonitor, reinterpret_cast<LPARAM>(&desktop)) ||
        !IntersectRect(&clipped, &region, &desktop) || !EqualRect(&clipped, &region)) return {};
    return CaptureScreenPixels(region, outputSize, includePointer);
}

Image CropImage(const Image& image, RECT source) {
    if (image.Empty()) {
        return {};
    }
    source.left = std::clamp(source.left, 0L, static_cast<LONG>(image.width));
    source.right = std::clamp(source.right, source.left, static_cast<LONG>(image.width));
    source.top = std::clamp(source.top, 0L, static_cast<LONG>(image.height));
    source.bottom = std::clamp(source.bottom, source.top, static_cast<LONG>(image.height));
    Image cropped = NewImage(source.right - source.left, source.bottom - source.top);
    if (!cropped.Empty()) {
        for (int row = 0; row < cropped.height; ++row) {
            const auto start = static_cast<std::size_t>(source.top + row) * image.width + source.left;
            std::copy_n(image.pixels.data() + start, cropped.width,
                        cropped.pixels.data() + static_cast<std::size_t>(row) * cropped.width);
        }
    }
    return cropped;
}

void DrawImage(HDC target, const Image& image, RECT destination) {
    const auto width = static_cast<std::int64_t>(destination.right) - destination.left;
    const auto height = static_cast<std::int64_t>(destination.bottom) - destination.top;
    if (!target || image.Empty() || width <= 0 || height <= 0 ||
        width > std::numeric_limits<int>::max() || height > std::numeric_limits<int>::max()) {
        return;
    }
    const auto info = BitmapInfo(image.width, image.height);
    StretchDIBits(target, destination.left, destination.top, static_cast<int>(width),
                  static_cast<int>(height), 0, 0, image.width, image.height, image.pixels.data(),
                  &info, DIB_RGB_COLORS, SRCCOPY);
}

bool CopyTextToClipboard(HWND owner, std::wstring_view text) {
    constexpr auto maxLength = std::numeric_limits<std::size_t>::max() / sizeof(wchar_t) - 1;
    if (!owner || text.empty() || text.size() > maxLength || text.find(L'\0') != text.npos) {
        return false;
    }

    const auto bytes = text.size() * sizeof(wchar_t);
    auto memory = OwnHandle(GlobalAlloc(GMEM_MOVEABLE, bytes + sizeof(wchar_t)), GlobalFree);
    {
        const LockedMemory locked(memory.get());
        if (!locked.Data()) {
            return false;
        }
        std::memcpy(locked.Data(), text.data(), bytes);
        std::memset(locked.Data() + bytes, 0, sizeof(wchar_t));
    }

    const ClipboardAccess clipboard(owner);
    return clipboard && EmptyClipboard() && PublishClipboardFormat(CF_UNICODETEXT, memory);
}

bool CopyImageToClipboard(HWND owner, const Image& image) {
    if (!owner || image.Empty()) {
        return false;
    }
    const bool hasAlpha = std::any_of(image.pixels.begin(), image.pixels.end(), [](std::uint32_t pixel) {
        return (pixel & AlphaMask) != AlphaMask;
    });
    auto dibV5 = MakeDibV5(image);
    auto legacyDib = hasAlpha ? ClipboardMemory{nullptr, GlobalFree} : MakeLegacyDib(image);
    const UINT pngFormat = hasAlpha ? RegisterClipboardFormatW(L"PNG") : 0;
    auto png = pngFormat ? MakeClipboardPng(image) : ClipboardMemory{nullptr, GlobalFree};
    if (!dibV5 && !legacyDib && !png) {
        return false;
    }
    const ClipboardAccess clipboard(owner);
    if (!clipboard || !EmptyClipboard()) {
        return false;
    }
    // Prefer PNG for apps that ignore the alpha mask in CF_DIBV5.
    const bool setPng = PublishClipboardFormat(pngFormat, png);
    const bool setDibV5 = PublishClipboardFormat(CF_DIBV5, dibV5);
    const bool setLegacyDib = PublishClipboardFormat(CF_DIB, legacyDib);
    return setPng || setDibV5 || setLegacyDib;
}

Image ReadClipboardImage(HWND owner) {
    const ClipboardAccess clipboard(owner);
    if (!clipboard) {
        return {};
    }
    // Windows may synthesize CF_DIBV5 from a legacy bitmap and lose its separate PNG alpha channel.
    if (const UINT pngFormat = RegisterClipboardFormatW(L"PNG"); pngFormat != 0) {
        if (auto image = ReadPng(GetClipboardData(pngFormat)); !image.Empty()) {
            return image;
        }
    }
    if (auto image = ReadDib(GetClipboardData(CF_DIBV5)); !image.Empty()) {
        return image;
    }
    if (auto image = ReadDib(GetClipboardData(CF_DIB)); !image.Empty()) {
        return image;
    }
    return ReadBitmap(static_cast<HBITMAP>(GetClipboardData(CF_BITMAP)));
}

bool SaveImageAsPng(const Image& image, const wchar_t* path) {
    if (image.Empty() || !path || !*path) {
        return false;
    }
    const DWORD bufferSize = GetFullPathNameW(path, 0, nullptr, nullptr);
    if (!bufferSize) {
        return false;
    }
    std::wstring destination(bufferSize, L'\0');
    wchar_t* filename{};
    const DWORD length = GetFullPathNameW(path, bufferSize, destination.data(), &filename);
    if (!length || length >= bufferSize || !filename || !*filename) {
        return false;
    }
    std::wstring temporary(destination.data(), static_cast<std::size_t>(filename - destination.data()));
    destination.resize(length);
    GUID guid{};
    wchar_t suffix[39]{};
    if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, suffix, 39)) {
        return false;
    }
    temporary.append(L".glimpshot-").append(suffix).append(L".tmp");
    const HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    CloseHandle(file);
    // Replace an existing image only after WIC has finished and closed the new one.
    if (WritePng(image, temporary.c_str()) &&
        MoveFileExW(temporary.c_str(), destination.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        return true;
    }
    DeleteFileW(temporary.c_str());
    return false;
}

}  // namespace glimpshot
