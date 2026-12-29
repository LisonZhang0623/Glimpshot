#include "gif_encoder.h"

#include <wincodec.h>

#include <algorithm>
#include <array>
#include <limits>
#include <string>

namespace glimpshot {
namespace {

constexpr unsigned kMaxDurationCs = 1000;
constexpr std::size_t kMaxFrames = 100;
constexpr int kMaxDimension = 65535;

template <class T>
class ComObject {
public:
    ComObject() = default;
    ComObject(const ComObject&) = delete;
    ComObject& operator=(const ComObject&) = delete;
    ~ComObject() {
        if (value_) {
            value_->Release();
        }
    }

    T** Receive() noexcept { return &value_; }
    T* Get() const noexcept { return value_; }
    T* operator->() const noexcept { return value_; }

private:
    T* value_{};
};

class ComApartment {
public:
    ComApartment() : result_(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) {}
    ComApartment(const ComApartment&) = delete;
    ComApartment& operator=(const ComApartment&) = delete;
    ~ComApartment() {
        if (SUCCEEDED(result_)) {
            CoUninitialize();
        }
    }

    bool Ready() const noexcept {
        return SUCCEEDED(result_) || result_ == RPC_E_CHANGED_MODE;
    }

private:
    HRESULT result_;
};

bool ValidFrames(std::span<const GifFrame> frames) {
    if (frames.empty() || frames.size() > kMaxFrames) {
        return false;
    }
    const Image& first = frames.front().image;
    if (first.Empty() || first.width > kMaxDimension || first.height > kMaxDimension ||
        first.pixels.size() > std::numeric_limits<UINT>::max() / sizeof(std::uint32_t)) {
        return false;
    }
    unsigned remaining = kMaxDurationCs;
    for (const auto& frame : frames) {
        if (frame.image.width != first.width || frame.image.height != first.height ||
            frame.image.Empty() || frame.delayCs == 0 || frame.delayCs > remaining) {
            return false;
        }
        remaining -= frame.delayCs;
    }
    return true;
}

bool SetDimension(IWICMetadataQueryWriter* metadata, const wchar_t* name, int dimension) {
    PROPVARIANT value{};
    value.vt = VT_UI2;
    value.uiVal = static_cast<USHORT>(dimension);
    return SUCCEEDED(metadata->SetMetadataByName(name, &value));
}

bool SetGlobalMetadata(IWICBitmapEncoder* encoder, int width, int height) {
    ComObject<IWICMetadataQueryWriter> metadata;
    if (FAILED(encoder->GetMetadataQueryWriter(metadata.Receive()))) {
        return false;
    }
    std::array<BYTE, 11> signature{'N', 'E', 'T', 'S', 'C', 'A', 'P', 'E', '2', '.', '0'};
    std::array<BYTE, 4> loop{3, 1, 0, 0};
    PROPVARIANT application{};
    application.vt = VT_UI1 | VT_VECTOR;
    application.caub.cElems = static_cast<ULONG>(signature.size());
    application.caub.pElems = signature.data();
    PROPVARIANT data{};
    data.vt = VT_UI1 | VT_VECTOR;
    data.caub.cElems = static_cast<ULONG>(loop.size());
    data.caub.pElems = loop.data();
    return SetDimension(metadata.Get(), L"/logscrdesc/Width", width) &&
           SetDimension(metadata.Get(), L"/logscrdesc/Height", height) &&
           SUCCEEDED(metadata->SetMetadataByName(L"/appext/Application", &application)) &&
           SUCCEEDED(metadata->SetMetadataByName(L"/appext/Data", &data));
}

bool SetFrameMetadata(IWICBitmapFrameEncode* frame, unsigned delay) {
    ComObject<IWICMetadataQueryWriter> metadata;
    if (FAILED(frame->GetMetadataQueryWriter(metadata.Receive()))) {
        return false;
    }
    PROPVARIANT duration{};
    duration.vt = VT_UI2;
    duration.uiVal = static_cast<USHORT>(delay);
    PROPVARIANT disposal{};
    disposal.vt = VT_UI1;
    disposal.bVal = 1;
    return SUCCEEDED(metadata->SetMetadataByName(L"/grctlext/Delay", &duration)) &&
           SUCCEEDED(metadata->SetMetadataByName(L"/grctlext/Disposal", &disposal));
}

bool EncodeFrame(IWICImagingFactory* factory, IWICBitmapEncoder* encoder, const GifFrame& frame) {
    const auto& image = frame.image;
    const auto width = static_cast<UINT>(image.width);
    const auto height = static_cast<UINT>(image.height);
    const auto stride = static_cast<UINT>(width * sizeof(std::uint32_t));
    const auto bytes = static_cast<UINT>(image.pixels.size() * sizeof(std::uint32_t));
    const auto* pixels = reinterpret_cast<const BYTE*>(image.pixels.data());
    ComObject<IWICBitmap> bitmap;
    ComObject<IWICPalette> palette;
    ComObject<IWICFormatConverter> converter;
    if (FAILED(factory->CreateBitmapFromMemory(width, height, GUID_WICPixelFormat32bppBGR,
                                                stride, bytes, const_cast<BYTE*>(pixels), bitmap.Receive())) ||
        FAILED(factory->CreatePalette(palette.Receive())) ||
        FAILED(palette->InitializeFromBitmap(bitmap.Get(), 256, FALSE)) ||
        FAILED(factory->CreateFormatConverter(converter.Receive())) ||
        FAILED(converter->Initialize(bitmap.Get(), GUID_WICPixelFormat8bppIndexed,
                                     WICBitmapDitherTypeErrorDiffusion, palette.Get(), 0.0,
                                     WICBitmapPaletteTypeCustom))) {
        return false;
    }

    ComObject<IWICBitmapFrameEncode> encoded;
    WICPixelFormatGUID format = GUID_WICPixelFormat8bppIndexed;
    return SUCCEEDED(encoder->CreateNewFrame(encoded.Receive(), nullptr)) &&
           SUCCEEDED(encoded->Initialize(nullptr)) &&
           SUCCEEDED(encoded->SetSize(width, height)) &&
           SUCCEEDED(encoded->SetPixelFormat(&format)) &&
           IsEqualGUID(format, GUID_WICPixelFormat8bppIndexed) &&
           SUCCEEDED(encoded->SetPalette(palette.Get())) &&
           SetFrameMetadata(encoded.Get(), frame.delayCs) &&
           SUCCEEDED(encoded->WriteSource(converter.Get(), nullptr)) &&
           SUCCEEDED(encoded->Commit());
}

bool WriteGif(std::span<const GifFrame> frames, const wchar_t* temporary) {
    const ComApartment apartment;
    ComObject<IWICImagingFactory> factory;
    ComObject<IWICStream> stream;
    ComObject<IWICBitmapEncoder> encoder;
    const auto& first = frames.front().image;
    if (!apartment.Ready() ||
        FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_IWICImagingFactory, reinterpret_cast<void**>(factory.Receive()))) ||
        FAILED(factory->CreateStream(stream.Receive())) ||
        FAILED(stream->InitializeFromFilename(temporary, GENERIC_WRITE)) ||
        FAILED(factory->CreateEncoder(GUID_ContainerFormatGif, &GUID_VendorMicrosoft, encoder.Receive())) ||
        FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) ||
        !SetGlobalMetadata(encoder.Get(), first.width, first.height)) {
        return false;
    }
    for (const auto& frame : frames) {
        if (!EncodeFrame(factory.Get(), encoder.Get(), frame)) {
            return false;
        }
    }
    return SUCCEEDED(encoder->Commit());
}

bool WriteAndReplace(std::span<const GifFrame> frames, const wchar_t* path) {
    const DWORD capacity = GetFullPathNameW(path, 0, nullptr, nullptr);
    if (!capacity) {
        return false;
    }
    std::wstring destination(capacity, L'\0');
    wchar_t* name{};
    const DWORD length = GetFullPathNameW(path, capacity, destination.data(), &name);
    if (!length || length >= capacity || !name || !*name) {
        return false;
    }
    std::wstring temporary(destination.data(), static_cast<std::size_t>(name - destination.data()));
    destination.resize(length);
    GUID id{};
    wchar_t suffix[39]{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, suffix, 39)) {
        return false;
    }
    temporary.append(L".glimpshot-").append(suffix).append(L".tmp");
    const HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    CloseHandle(file);
    struct RemoveTemporary {
        const std::wstring& path;
        ~RemoveTemporary() { DeleteFileW(path.c_str()); }
    } cleanup{temporary};
    return WriteGif(frames, temporary.c_str()) &&
           MoveFileExW(temporary.c_str(), destination.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
}

}  // namespace

SIZE GifOutputSize(RECT region) noexcept {
    constexpr LONG kMaxWidth = 960;
    constexpr LONG kMaxHeight = 540;
    const auto width = static_cast<std::int64_t>(region.right) - region.left;
    const auto height = static_cast<std::int64_t>(region.bottom) - region.top;
    if (width <= 0 || height <= 0) return {};
    if (width <= kMaxWidth && height <= kMaxHeight) {
        return {static_cast<LONG>(width), static_cast<LONG>(height)};
    }
    if (width * kMaxHeight >= height * kMaxWidth) {
        return {kMaxWidth, static_cast<LONG>(std::max<std::int64_t>(1, height * kMaxWidth / width))};
    }
    return {static_cast<LONG>(std::max<std::int64_t>(1, width * kMaxHeight / height)), kMaxHeight};
}

bool EncodeGif(std::span<const GifFrame> frames, const wchar_t* path) {
    if (!path || !*path || !ValidFrames(frames)) {
        return false;
    }
    try {
        return WriteAndReplace(frames, path);
    } catch (...) {
        return false;
    }
}

}  // namespace glimpshot
