#include "gif_encoder.h"

#include <wincodec.h>

#include <array>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <thread>

namespace {

constexpr int kWidth = 31;
constexpr int kHeight = 23;
constexpr std::uint32_t kBackground = 0xff1b4679;
constexpr std::array kInks{0xffd52f44u, 0xff5bbe2au, 0xff2336cdu};
constexpr std::array kDelays{7u, 13u, 23u};

template <class T>
class ComObject {
public:
    ComObject() = default;
    ComObject(const ComObject&) = delete;
    ComObject& operator=(const ComObject&) = delete;
    ~ComObject() {
        if (value_) value_->Release();
    }
    T** Receive() { return &value_; }
    T* Get() const { return value_; }
    T* operator->() const { return value_; }
private:
    T* value_{};
};

class TestFile {
public:
    TestFile() {
        wchar_t fixtureDirectory[MAX_PATH]{};
        const DWORD length = GetCurrentDirectoryW(MAX_PATH, fixtureDirectory);
        if (length && length < MAX_PATH && !GetTempFileNameW(fixtureDirectory, L"gli", 0, path_)) {
            path_[0] = L'\0';
        }
    }
    TestFile(const TestFile&) = delete;
    TestFile& operator=(const TestFile&) = delete;
    ~TestFile() {
        if (*path_) DeleteFileW(path_);
    }
    const wchar_t* Path() const { return path_; }
private:
    wchar_t path_[MAX_PATH]{};
};

int Fail(const char* reason) {
    std::fprintf(stderr, "%s\n", reason);
    return EXIT_FAILURE;
}

glimpshot::GifFrame MakeFrame(std::size_t index) {
    glimpshot::Image image{kWidth, kHeight, std::vector<std::uint32_t>(kWidth * kHeight, kBackground)};
    const int start = static_cast<int>(index) * 7 + 2;
    for (int y = 5; y < 16; ++y) {
        for (int x = start; x < start + 6; ++x) {
            image.pixels[y * kWidth + x] = kInks[index];
        }
    }
    return {std::move(image), kDelays[index]};
}

bool ReadWord(IWICMetadataQueryReader* metadata, const wchar_t* path, unsigned expected) {
    PROPVARIANT value{};
    const bool correct = SUCCEEDED(metadata->GetMetadataByName(path, &value)) &&
                         value.vt == VT_UI2 && value.uiVal == expected;
    PropVariantClear(&value);
    return correct;
}

bool ReadBytes(IWICMetadataQueryReader* metadata, const wchar_t* path, const void* bytes, std::size_t size) {
    PROPVARIANT value{};
    const bool correct = SUCCEEDED(metadata->GetMetadataByName(path, &value)) &&
                         value.vt == (VT_UI1 | VT_VECTOR) && value.caub.cElems >= size &&
                         std::memcmp(value.caub.pElems, bytes, size) == 0;
    PropVariantClear(&value);
    return correct;
}

bool CheckAnimation(const wchar_t* path, std::span<const glimpshot::GifFrame> expected) {
    ComObject<IWICImagingFactory> factory;
    ComObject<IWICBitmapDecoder> decoder;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_IWICImagingFactory, reinterpret_cast<void**>(factory.Receive()))) ||
        FAILED(factory->CreateDecoderFromFilename(path, &GUID_VendorMicrosoft, GENERIC_READ,
                                                   WICDecodeMetadataCacheOnLoad, decoder.Receive()))) {
        std::fputs("Could not decode the generated GIF using WIC.\n", stderr);
        return false;
    }
    GUID container{};
    UINT count = 0;
    ComObject<IWICMetadataQueryReader> global;
    constexpr char application[] = "NETSCAPE2.0";
    constexpr std::array<BYTE, 4> forever{3, 1, 0, 0};
    if (FAILED(decoder->GetContainerFormat(&container)) || !IsEqualGUID(container, GUID_ContainerFormatGif) ||
        FAILED(decoder->GetFrameCount(&count)) || count != expected.size() ||
        FAILED(decoder->GetMetadataQueryReader(global.Receive())) ||
        !ReadWord(global.Get(), L"/logscrdesc/Width", kWidth) ||
        !ReadWord(global.Get(), L"/logscrdesc/Height", kHeight) ||
        !ReadBytes(global.Get(), L"/appext/Application", application, sizeof(application) - 1) ||
        !ReadBytes(global.Get(), L"/appext/Data", forever.data(), forever.size())) {
        std::fputs("GIF frame count, logical dimensions, or loop metadata were incorrect.\n", stderr);
        return false;
    }
    for (UINT index = 0; index < count; ++index) {
        ComObject<IWICBitmapFrameDecode> frame;
        ComObject<IWICMetadataQueryReader> metadata;
        ComObject<IWICFormatConverter> pixels;
        UINT width{}, height{};
        std::array<std::uint32_t, kWidth * kHeight> decoded{};
        if (FAILED(decoder->GetFrame(index, frame.Receive())) ||
            FAILED(frame->GetSize(&width, &height)) || width != kWidth || height != kHeight ||
            FAILED(frame->GetMetadataQueryReader(metadata.Receive())) ||
            !ReadWord(metadata.Get(), L"/grctlext/Delay", expected[index].delayCs) ||
            !ReadWord(metadata.Get(), L"/imgdesc/Left", 0) ||
            !ReadWord(metadata.Get(), L"/imgdesc/Top", 0) ||
            FAILED(factory->CreateFormatConverter(pixels.Receive())) ||
            FAILED(pixels->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA,
                                      WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) ||
            FAILED(pixels->CopyPixels(nullptr, kWidth * sizeof(std::uint32_t), sizeof(decoded),
                                      reinterpret_cast<BYTE*>(decoded.data())))) {
            std::fprintf(stderr, "Incorrect dimensions, delay, or unavailable pixels in frame %u.\n", index);
            return false;
        }
        for (std::size_t i = 0; i < decoded.size(); ++i) {
            if (decoded[i] != expected[index].image.pixels[i]) {
                std::fprintf(stderr, "Incorrect pixel in GIF frame %u: %08x vs %08x.\n",
                    index, decoded[i], expected[index].image.pixels[i]);
                return false;
            }
        }
    }
    return true;
}

int Check() {
    using namespace glimpshot;
    const TestFile file;
    if (!*file.Path()) return Fail("Unable to create an isolated temporary fixture.");
    std::array frames{MakeFrame(0), MakeFrame(1), MakeFrame(2)};
    bool encoded{};
    std::thread worker([&] { encoded = EncodeGif(frames, file.Path()); });
    worker.join();
    if (!encoded || !CheckAnimation(file.Path(), frames)) return Fail("Background GIF encoding failed.");

    auto longer = frames;
    longer.back().delayCs = 980;
    const HANDLE lock = CreateFileW(file.Path(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (lock == INVALID_HANDLE_VALUE) return Fail("Unable to lock the existing GIF fixture.");
    const bool unexpectedlyReplaced = EncodeGif(longer, file.Path());
    CloseHandle(lock);
    if (unexpectedlyReplaced || !CheckAnimation(file.Path(), frames)) {
        return Fail("Failed replacement modified the original file.");
    }
    if (!EncodeGif(longer, file.Path()) || !CheckAnimation(file.Path(), longer)) {
        return Fail("Retry or encoding exactly 10 seconds failed.");
    }
    ++longer.back().delayCs;
    if (EncodeGif(longer, file.Path())) return Fail("Duration beyond 10 seconds was accepted.");
    longer.back().delayCs = 0;
    if (EncodeGif(longer, file.Path())) return Fail("Zero frame delay was accepted.");
    longer.back() = MakeFrame(2);
    --longer.back().image.width;
    if (EncodeGif(longer, file.Path())) return Fail("A mismatched frame was accepted.");
    longer.back() = MakeFrame(2);
    longer.back().delayCs = 980;
    if (!CheckAnimation(file.Path(), longer)) return Fail("Invalid input modified the original file.");
    std::puts("Passed: WIC decoding, moving frames, delays, infinite loop, replacement rollback and retry.");
    return EXIT_SUCCESS;
}

}  // namespace

int main() {
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return Fail("Could not initialize COM.");
    const int result = Check();
    CoUninitialize();
    return result;
}
