#include "video_encoder.h"

#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>

namespace glimpshot {
namespace {

using Microsoft::WRL::ComPtr;
using Tick = std::int64_t;

constexpr LONG kMinSide = 64;
constexpr LONG kLongSide = 1920;
constexpr LONG kShortSide = 1080;

#define CHECK_HR(expr) do { const HRESULT result = (expr); if (FAILED(result)) return result; } while (false)

HRESULT VideoType(IMFMediaType* type, SIZE size, bool compressed) {
    CHECK_HR(type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video));
    CHECK_HR(type->SetGUID(MF_MT_SUBTYPE, compressed ? MFVideoFormat_H264 : MFVideoFormat_NV12));
    CHECK_HR(type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive));
    CHECK_HR(MFSetAttributeSize(type, MF_MT_FRAME_SIZE, size.cx, size.cy));
    CHECK_HR(MFSetAttributeRatio(type, MF_MT_FRAME_RATE, kVideoFps, 1));
    CHECK_HR(MFSetAttributeRatio(type, MF_MT_PIXEL_ASPECT_RATIO, 1, 1));
    if (compressed) {
        const auto bitrate = std::clamp(size.cx * size.cy * 4, 600'000L, 8'000'000L);
        CHECK_HR(type->SetUINT32(MF_MT_AVG_BITRATE, bitrate));
    } else {
        CHECK_HR(type->SetUINT32(MF_MT_DEFAULT_STRIDE, size.cx));
    }
    return S_OK;
}

HRESULT AudioType(IMFMediaType* type, bool compressed) {
    CHECK_HR(type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio));
    CHECK_HR(type->SetGUID(MF_MT_SUBTYPE, compressed ? MFAudioFormat_AAC : MFAudioFormat_PCM));
    CHECK_HR(type->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16));
    CHECK_HR(type->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kAudioRate));
    CHECK_HR(type->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2));
    CHECK_HR(type->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, compressed ? 16000 : kAudioRate * 4));
    if (!compressed) CHECK_HR(type->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4));
    return S_OK;
}

HRESULT AddStream(IMFSinkWriter* writer, SIZE size, bool video, DWORD& index) {
    ComPtr<IMFMediaType> input, output;
    CHECK_HR(MFCreateMediaType(&input));
    CHECK_HR(MFCreateMediaType(&output));
    CHECK_HR(video ? VideoType(output.Get(), size, true) : AudioType(output.Get(), true));
    CHECK_HR(video ? VideoType(input.Get(), size, false) : AudioType(input.Get(), false));
    CHECK_HR(writer->AddStream(output.Get(), &index));
    return writer->SetInputMediaType(index, input.Get(), nullptr);
}

// Convert top-down BGRA to limited-range NV12, averaging chroma over each
// 2x2 block. The native H.264 encoder can consume this layout directly.
void ConvertFrame(const Image& image, BYTE* luma) {
    const auto width = image.width;
    auto* chroma = luma + width * image.height;
    for (int y = 0; y < image.height; y += 2) {
        for (int x = 0; x < width; x += 2) {
            int red = 0, green = 0, blue = 0;
            const auto offset = y * width + x;
            for (int row = 0; row < 2; ++row) {
                for (int col = 0; col < 2; ++col) {
                    const int index = offset + row * width + col;
                    const auto pixel = image.pixels[index];
                    const int r = (pixel >> 16) & 255, g = (pixel >> 8) & 255, b = pixel & 255;
                    luma[index] = static_cast<BYTE>(16 + ((66 * r + 129 * g + 25 * b + 128) >> 8));
                    red += r;
                    green += g;
                    blue += b;
                }
            }
            *chroma++ = static_cast<BYTE>(128 + ((-38 * red - 74 * green + 112 * blue + 512) >> 10));
            *chroma++ = static_cast<BYTE>(128 + ((112 * red - 94 * green - 18 * blue + 512) >> 10));
        }
    }
}

template<class Fill>
HRESULT Submit(IMFSinkWriter* writer, DWORD stream, Tick start, Tick end, DWORD length, Fill fill) {
    ComPtr<IMFMediaBuffer> buffer;
    CHECK_HR(MFCreateMemoryBuffer(length, &buffer));
    BYTE* data{};
    CHECK_HR(buffer->Lock(&data, nullptr, nullptr));
    fill(data);
    CHECK_HR(buffer->Unlock());
    CHECK_HR(buffer->SetCurrentLength(length));
    ComPtr<IMFSample> sample;
    CHECK_HR(MFCreateSample(&sample));
    CHECK_HR(sample->AddBuffer(buffer.Get()));
    CHECK_HR(sample->SetSampleTime(start));
    CHECK_HR(sample->SetSampleDuration(end - start));
    return writer->WriteSample(stream, sample.Get());
}

} // namespace

SIZE VideoOutputSize(RECT region) noexcept {
    const auto width = static_cast<Tick>(region.right) - region.left;
    const auto height = static_cast<Tick>(region.bottom) - region.top;
    if (width < kMinSide || height < kMinSide) return {};
    const auto maxWidth = width >= height ? kLongSide : kShortSide;
    const auto maxHeight = width >= height ? kShortSide : kLongSide;
    auto w = std::min<Tick>(width, maxWidth);
    auto h = std::min<Tick>(height, maxHeight);
    if (w * height > h * width) w = h * width / height;
    else h = w * height / width;
    if (w < kMinSide || h < kMinSide) return {};
    return {static_cast<LONG>(w & ~1LL), static_cast<LONG>(h & ~1LL)};
}

struct VideoEncoder::Impl {
    HMODULE platform{}, readWrite{};
    bool initialized{};
    bool ownsFile{};
    bool audio{};
    SIZE size{};
    DWORD videoStream{}, audioStream{};
    Tick lastFrameEnd{}, audioFrames{};
    std::wstring destination, temporary;
    ComPtr<IMFByteStream> file;
    ComPtr<IMFSinkWriter> writer;

    void Close() {
        writer.Reset();
        if (file) {
            file->Close();
            file.Reset();
        }
    }
    ~Impl() {
        Close();
        if (ownsFile) DeleteFileW(temporary.c_str());
        if (initialized) MFShutdown();
        if (readWrite) FreeLibrary(readWrite);
        if (platform) FreeLibrary(platform);
    }
};

VideoEncoder::VideoEncoder() : impl_(std::make_unique<Impl>()) {}
VideoEncoder::~VideoEncoder() = default;

HRESULT VideoEncoder::Open(const std::wstring& destination, SIZE size, bool audio) {
    auto& state = *impl_;
    const auto valid = VideoOutputSize({0, 0, size.cx, size.cy});
    if (state.platform || state.readWrite || destination.empty() || !valid.cx ||
        valid.cx != size.cx || valid.cy != size.cy) {
        return E_INVALIDARG;
    }
    // Resolve the optional Windows media DLLs before the first delay-load call.
    state.platform = LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    state.readWrite = LoadLibraryExW(L"mfreadwrite.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!state.platform || !state.readWrite) return HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND);
    CHECK_HR(MFStartup(MF_VERSION, MFSTARTUP_LITE));
    state.initialized = true;
    state.size = size;
    state.audio = audio;
    state.destination = destination;

    GUID id{};
    wchar_t name[40]{};
    CHECK_HR(CoCreateGuid(&id));
    if (!StringFromGUID2(id, name, static_cast<int>(std::size(name)))) return E_FAIL;
    state.temporary = destination.substr(0, destination.find_last_of(L"\\/") + 1)
        + L"Glimpshot-" + name + L".mp4";
    CHECK_HR(MFCreateFile(MF_ACCESSMODE_READWRITE, MF_OPENMODE_FAIL_IF_EXIST, MF_FILEFLAGS_NONE,
                          state.temporary.c_str(), &state.file));
    state.ownsFile = true;
    ComPtr<IMFAttributes> options;
    CHECK_HR(MFCreateAttributes(&options, 1));
    CHECK_HR(options->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4));
    CHECK_HR(MFCreateSinkWriterFromURL(nullptr, state.file.Get(), options.Get(), &state.writer));
    CHECK_HR(AddStream(state.writer.Get(), size, true, state.videoStream));
    if (audio) CHECK_HR(AddStream(state.writer.Get(), size, false, state.audioStream));
    return state.writer->BeginWriting();
}

HRESULT VideoEncoder::WriteFrame(const Image& frame, Tick start, Tick end) {
    auto& state = *impl_;
    if (!state.writer || frame.width != state.size.cx || frame.height != state.size.cy ||
        frame.Empty() || start != state.lastFrameEnd || end <= start) return E_INVALIDARG;
    const DWORD length = static_cast<DWORD>(frame.pixels.size() * 3 / 2);
    CHECK_HR(Submit(state.writer.Get(), state.videoStream, start, end, length,
                    [&](BYTE* data) { ConvertFrame(frame, data); }));
    state.lastFrameEnd = end;
    return S_OK;
}

HRESULT VideoEncoder::WriteAudio(std::span<const std::int16_t> stereo) {
    auto& state = *impl_;
    if (!state.writer || !state.audio || stereo.empty() || stereo.size() % 2 ||
        stereo.size() > kAudioRate * 2) return E_INVALIDARG;
    const Tick next = state.audioFrames + static_cast<Tick>(stereo.size() / 2);
    const auto ticks = [](Tick frames) { return frames * kMediaSecond / kAudioRate; };
    CHECK_HR(Submit(state.writer.Get(), state.audioStream, ticks(state.audioFrames), ticks(next),
                    static_cast<DWORD>(stereo.size_bytes()),
                    [&](BYTE* data) { std::memcpy(data, stereo.data(), stereo.size_bytes()); }));
    state.audioFrames = next;
    return S_OK;
}

HRESULT VideoEncoder::Finish(bool overwrite, std::wstring& recovery) {
    auto& state = *impl_;
    recovery.clear();
    if (!state.writer || !state.lastFrameEnd || (state.audio && !state.audioFrames)) return E_UNEXPECTED;
    const auto result = state.writer->Finalize();
    state.Close();
    if (FAILED(result)) return result;
    state.ownsFile = false;
    if (!MoveFileExW(state.temporary.c_str(), state.destination.c_str(),
                     MOVEFILE_WRITE_THROUGH | (overwrite ? MOVEFILE_REPLACE_EXISTING : 0))) {
        const auto error = GetLastError();
        recovery = std::move(state.temporary);
        return HRESULT_FROM_WIN32(error);
    }
    return S_OK;
}

#undef CHECK_HR
} // namespace glimpshot
