#include "video_encoder.h"
#include "recording_audio.h"
#include "recording_panel.h"
#include "screen_recording.h"
#include "synthetic_audio.h"

#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <thread>

namespace {
using namespace glimpshot;
using Microsoft::WRL::ComPtr;

void Require(bool ok, const char* label, HRESULT hr = S_OK) {
    if (!ok) {
        std::fprintf(stderr, "%s (0x%08lX)\n", label, static_cast<unsigned long>(hr));
        std::exit(1);
    }
}

void Check(HRESULT hr, const char* label) {
    Require(SUCCEEDED(hr), label, hr);
}

constexpr SIZE size{320, 180};

void CheckPanelPlacement() {
    const RECT primary{0,0,1920,1040}, secondary{-2560,-480,0,920};
    const auto verify = [](RECT selection, RECT work, LONG dpi, bool avoid) {
        const LONG width = MulDiv(489, dpi, 96), height = MulDiv(279, dpi, 96);
        const auto pos = RecordingPanelPosition(selection,work,width,height);
        const RECT panel{pos.x,pos.y,pos.x+width,pos.y+height};
        RECT overlap{};
        Require(panel.left >= work.left && panel.top >= work.top &&
                panel.right <= work.right && panel.bottom <= work.bottom, "Recording panel off-screen");
        Require(!avoid || !IntersectRect(&overlap,&panel,&selection), "Panel obscures a partial selection");
    };
    for (LONG dpi : {96,120,144,192}) {
        verify({120,120,780,560}, primary, dpi, true);
        verify({-1250,-410,-40,850}, secondary, dpi, true);
        verify({-2480,-420,-110,30}, secondary, dpi, true);
        verify({-2150,170,-180,850}, secondary, dpi, true);
        verify({-700,-300,350,650}, secondary, dpi, true);
        verify({-4000,0,-3900,100}, primary, dpi, true);
        verify(primary, primary, dpi, false);
        verify(secondary, secondary, dpi, false);
    }
}

void CheckMixer() {
    // Synthetic stereo playback at 44.1 kHz and a 16 kHz mono microphone.
    std::array<float, 882> playback{};
    std::array<std::int16_t, 160> mic{};
    for (std::size_t i = 0; i < playback.size(); i += 2) {
        playback[i] = 0.5f;
        playback[i + 1] = -0.5f;
    }
    mic.fill(16384);
    AudioMixer mix(true);
    mix.Add({44100, 2, 4, true}, reinterpret_cast<const BYTE*>(playback.data()), 441, 0);
    mix.Add({16000, 1, 2, false}, reinterpret_cast<const BYTE*>(mic.data()), 160, 240);
    std::array<std::int16_t, 1920> out{};
    mix.Read(out);
    for (int i = 0; i < 960; ++i) {
        const int voice = i >= 240 && i < 720 ? 8192 : 0;
        const int desktop = i < 480 ? 8192 : 0;
        Require(std::abs(out[2 * i] - (voice + desktop)) <= 1 &&
                std::abs(out[2 * i + 1] - (voice - desktop)) <= 1, "Incorrect mix or timing");
    }
    mix.Add({16000, 1, 2, false}, reinterpret_cast<const BYTE*>(mic.data()), 160, 960);
    mix.ClearPending();
    mix.Read(out);
    for (const auto value : out) Require(!value, "Paused audio leaked");
    AudioMixer single(false);
    single.Add({16000, 1, 2, false}, reinterpret_cast<const BYTE*>(mic.data()), 160, -100);
    single.Read(out);
    Require(out[0] >= 16382 && out[759] >= 16382 && !out[760], "Mono gain or clipping");
}

void Generate(const std::wstring& path, bool audio, bool replace) {
    VideoEncoder encoder;
    Check(encoder.Open(path, size, audio), "Open MP4");
    std::array<std::int16_t, 2 * kAudioRate / kVideoFps> pcm{};
    Image image{size.cx, size.cy, {}};
    image.pixels.resize(size.cx * size.cy);
    std::fill_n(image.pixels.begin(), size.cx * size.cy / 2, 0xffffffffu);
    Require(FAILED(encoder.WriteFrame(image, 0, 0)), "Zero-length frame accepted");
    Require(FAILED(encoder.WriteAudio({})), "Empty audio accepted");
    for (unsigned n = 0; n < kVideoFps; ++n) {
        Check(encoder.WriteFrame(image, n * kMediaSecond / kVideoFps, (n + 1) * kMediaSecond / kVideoFps),
              "Write video");
        if (audio) {
            for (unsigned i = 0; i < pcm.size() / 2; ++i) {
                pcm[i * 2] = pcm[i * 2 + 1] = i % 100 < 50 ? 1600 : -1600;
            }
            Check(encoder.WriteAudio(pcm), "Write audio");
        } else {
            Require(FAILED(encoder.WriteAudio(pcm)), "Silent recording accepted audio");
        }
    }
    std::wstring recovery;
    const auto hr = encoder.Finish(replace, recovery);
    if (replace) {
        Check(hr, "Complete MP4");
        Require(recovery.empty(), "Unexpected recovery path");
    } else {
        Require(FAILED(hr) && std::filesystem::exists(recovery), "Missing recovery file");
        std::filesystem::remove(recovery);
    }
}

void Inspect(const std::wstring& path, bool audio, std::int64_t ticks = kMediaSecond) {
    ComPtr<IMFSourceReader> reader;
    Check(MFCreateSourceReaderFromURL(path.c_str(), nullptr, &reader), "Reopen completed MP4");
    ComPtr<IMFMediaType> videoType, audioType;
    Check(reader->GetNativeMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), 0, &videoType), "Video missing");
    GUID kind{};
    UINT32 w{}, h{};
    Check(videoType->GetGUID(MF_MT_SUBTYPE, &kind), "Video subtype");
    Check(MFGetAttributeSize(videoType.Get(), MF_MT_FRAME_SIZE, &w, &h), "Video size");
    Require(kind == MFVideoFormat_H264 && w == static_cast<UINT32>(size.cx) && h == static_cast<UINT32>(size.cy), "Wrong video codec or size");
    const HRESULT hr = reader->GetNativeMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), 0, &audioType);
    Require(SUCCEEDED(hr) == audio, "Audio presence");
    if (audio) {
        Check(audioType->GetGUID(MF_MT_SUBTYPE, &kind), "Audio subtype");
        Require(kind == MFAudioFormat_AAC && MFGetAttributeUINT32(audioType.Get(), MF_MT_AUDIO_NUM_CHANNELS, 0) == 2
            && MFGetAttributeUINT32(audioType.Get(), MF_MT_AUDIO_SAMPLES_PER_SECOND, 0) == kAudioRate,
            "Wrong audio format");
    }
    PROPVARIANT duration{};
    Check(reader->GetPresentationAttribute(static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE), MF_PD_DURATION, &duration), "Duration");
    Require(duration.vt == VT_UI8 &&
            std::abs(static_cast<std::int64_t>(duration.uhVal.QuadPart) - ticks) < kMediaSecond / 10,
            "Incorrect presentation duration");
    PropVariantClear(&duration);

    ComPtr<IMFMediaType> output;
    Check(MFCreateMediaType(&output), "Decode type");
    Check(output->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video), "Decode major type");
    Check(output->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12), "Decode NV12");
    Check(reader->SetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), nullptr, output.Get()), "Set decoder");
    ComPtr<IMFSample> sample;
    for (int i = 0; i < 10 && !sample; ++i) {
        DWORD flags{};
        Check(reader->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), 0, nullptr, &flags, nullptr, &sample),
              "Decode video");
    }
    Require(sample != nullptr, "No decodable frame");
    ComPtr<IMFMediaBuffer> buffer;
    Check(sample->ConvertToContiguousBuffer(&buffer), "Get pixels");
    BYTE* data{};
    DWORD count{};
    Check(buffer->Lock(&data, nullptr, &count), "Read pixels");
    Require(count >= w * h && data[10 * w + 10] > 180 && data[(h - 10) * w + 10] < 60,
            "Video was flipped or corrupted");
    buffer->Unlock();
}

std::atomic_uint samples{};

Image FixtureFrame(RECT region, SIZE output, bool pointer) {
    Require(region.left == -320 && output.cx == size.cx && output.cy == size.cy && pointer, "Capture settings");
    Image frame{output.cx, output.cy, {}};
    frame.pixels.resize(output.cx * output.cy);
    std::fill_n(frame.pixels.begin(), frame.pixels.size() / 2, 0xffffffffu);
    ++samples;
    return frame;
}


// Decode AAC directly to memory. No playback renderer or capture endpoint.
void InspectTones(const std::wstring& path, bool playback, bool mic) {
    ComPtr<IMFSourceReader> reader;
    Check(MFCreateSourceReaderFromURL(path.c_str(), nullptr, &reader), "Reopen synthetic audio");
    constexpr auto stream = static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM);
    Check(reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE), "Deselect streams");
    Check(reader->SetStreamSelection(stream, TRUE), "Select audio");
    ComPtr<IMFMediaType> output;
    Check(MFCreateMediaType(&output), "PCM type");
    Check(output->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio), "Audio type");
    Check(output->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM), "PCM subtype");
    Check(output->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16), "PCM bits");
    Check(reader->SetCurrentMediaType(stream, nullptr, output.Get()), "Set AAC decoder");
    std::vector<std::int16_t> pcm;
    for (unsigned i = 0; i < 80; ++i) {
        DWORD flags{};
        ComPtr<IMFSample> sample;
        Check(reader->ReadSample(stream, 0, nullptr, &flags, nullptr, &sample), "Decode AAC");
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
        if (!sample) continue;
        ComPtr<IMFMediaBuffer> buffer;
        Check(sample->ConvertToContiguousBuffer(&buffer), "PCM buffer");
        BYTE* data{};
        DWORD length{};
        Check(buffer->Lock(&data, nullptr, &length), "Read PCM");
        Require(length % 4 == 0, "Broken stereo PCM");
        const auto prev = pcm.size();
        pcm.resize(prev + length / 2);
        std::memcpy(pcm.data() + prev, data, length);
        Check(buffer->Unlock(), "Unlock PCM");
    }
    Require(pcm.size() >= 2 * kAudioRate / 3, "Decoded audio too short");
    auto present = [&](int frequency, int channel) {
        // Skip the AAC priming and the last partial packet.
        double x = 0, y = 0;
        constexpr int start = kAudioRate / 10, count = kAudioRate / 5;
        for (int n = 0; n < count; ++n) {
            const double phase = 6.283185307179586 * frequency * n / kAudioRate;
            const auto value = pcm[(start + n) * 2 + channel];
            x += value * std::cos(phase);
            y += value * std::sin(phase);
        }
        return std::hypot(x, y) * 2 / count > 1500;
    };
    Require(present(300, 0) == playback && !present(300, 1), "Playback tone or stereo assignment");
    Require(present(1000, 0) == mic && present(1000, 1) == mic, "Microphone tone or mono duplication");
}

void CheckAudioSources(const std::wstring& path) {
    using namespace fixture;
    auto prepare = [&](ScreenRecording& job, bool playback = true, bool mic = true) {
        audio = {};
        job.path = path;
        job.region = {-320, 100, 0, 280};
        job.overwrite = job.pointer = true;
        job.systemAudio = playback;
        job.microphone = mic;
        job.durationLimit = kMediaSecond * 3 / 5;
    };
    auto released = [] {
        Require(!audio.devices && !audio.playback.running && !audio.microphone.running &&
                audio.playback.starts == audio.playback.stops && audio.microphone.starts == audio.microphone.stops,
                "Audio device left running");
    };
    for (unsigned mode = 0; mode < 4; ++mode) {
        ScreenRecording job;
        prepare(job, (mode & 1) != 0, (mode & 2) != 0);
        job.Run(FixtureFrame);
        released();
        Require(job.saved && job.problem.empty() && job.elapsed == job.durationLimit, "Bounded recording");
        Require(audio.playback.opens == (job.systemAudio ? 1u : 0u) &&
                audio.microphone.opens == (job.microphone ? 1u : 0u),
                "Opened an unselected device");
        Inspect(path, mode != 0, job.elapsed);
        if (mode != 0) InspectTones(path, job.systemAudio, job.microphone);
    }
    for (auto failure : {Failure::DenyMicrophone, Failure::NoPlayback, Failure::StartMicrophone,
                         Failure::DisconnectPlayback}) {
        ScreenRecording job;
        prepare(job);
        audio.failure = failure;
        const auto initialSize = std::filesystem::file_size(path);
        job.Run(FixtureFrame);
        released();
        const bool system = failure == Failure::NoPlayback || failure == Failure::DisconnectPlayback;
        Require(job.problem.find(system ? L"系统声音" : L"麦克风") != std::wstring::npos, "Wrong failure source");
        if (failure == Failure::DisconnectPlayback) {
            Require(job.saved && job.elapsed > 0, "Lost partial recording");
            Inspect(path, true, job.elapsed);
        } else {
            Require(!job.saved && initialSize == std::filesystem::file_size(path), "Overwrote on startup failure");
        }
    }
    {
        ScreenRecording job;
        prepare(job);
        job.permitted = [] { return false; };
        job.Run(FixtureFrame);
        Require(!audio.playback.opens && !audio.microphone.opens && !job.saved, "Started after revocation");
    }
    {
        ScreenRecording job;
        prepare(job);
        job.path = path + L"\\missing\\file.mp4";
        job.Run(FixtureFrame);
        released();
        Require(!job.saved && !job.problem.empty() && !audio.playback.starts, "Invalid output path");
    }
    {
        ScreenRecording job;
        prepare(job);
        const auto file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        Require(file != INVALID_HANDLE_VALUE, "Lock destination");
        job.Run(FixtureFrame);
        CloseHandle(file);
        released();
        Require(!job.saved && !job.problem.empty() && !job.recovery.empty(), "No recovery after destination lock");
        Inspect(job.recovery, true, job.elapsed);
        std::filesystem::remove(job.recovery);
    }
}

void CheckSession(const std::wstring& path, bool revoke) {
    fixture::audio = {};
    std::atomic_bool granted{true};
    samples = 0;
    ScreenRecording job;
    job.region = {-320, 100, 0, 280};
    job.path = path;
    job.overwrite = job.pointer = true;
    job.systemAudio = job.microphone = true;
    job.permitted = [&] { return granted.load(); };
    std::thread worker([&] { job.Run(FixtureFrame); });
    const auto until = GetTickCount64() + 6000;
    const auto waitFor = [&](auto condition) {
        while (!condition() && job.phase != RecordingPhase::Done && GetTickCount64() < until) Sleep(5);
        Require(condition(), "Timed out waiting for recording worker");
    };
    waitFor([&] { return samples >= 6; });
    job.pause = true;
    waitFor([&] { return job.phase == RecordingPhase::Paused; });
    const auto pausedAt = job.elapsed.load();
    const auto count = samples.load();
    Sleep(300);
    Require(job.elapsed == pausedAt && samples == count, "Capture during pause");
    Require(!fixture::audio.playback.running && !fixture::audio.microphone.running, "Audio active while paused");
    if (revoke) {
        granted = false;
        waitFor([&] { return job.phase == RecordingPhase::Done; });
        Require(samples == count, "Capture after revoked pause");
    } else {
        job.pause = false;
        waitFor([&] { return samples >= count + 6; });
        job.stop = true;
    }
    worker.join();
    Require(job.saved && job.problem.empty(), "Recording failed");
    Require(!fixture::audio.devices && fixture::audio.playback.starts == (revoke ? 1u : 2u), "Pause lifecycle");
    Inspect(path, true, job.elapsed);
}
} // namespace

int main() {
    CheckPanelPlacement();
    CheckMixer();
    Check(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "COM");
    Check(MFStartup(MF_VERSION), "Media Foundation");
    const auto oddRegion = VideoOutputSize({-643, 0, 0, 401});
    const auto fullRegion = VideoOutputSize({0, 0, 3840, 2160});
    Require(oddRegion.cx == 642 && oddRegion.cy == 400 && fullRegion.cx == 1920 && fullRegion.cy == 1080 &&
            !VideoOutputSize({0, 0, 4, 2}).cx, "Video sizing");
    const auto folder = std::filesystem::current_path() / (L"video-check-" + std::to_wstring(GetCurrentProcessId()));
    Require(std::filesystem::create_directory(folder), "Create fixture directory");
    const auto path = folder / L"测试视频.mp4";
    for (auto bounds : {SIZE{64, 64}, oddRegion, fullRegion, SIZE{1080, 1920}}) {
        VideoEncoder encoder;
        Check(encoder.Open(path.wstring(), bounds, false), "Open selected dimensions");
        Image image{bounds.cx, bounds.cy, {}};
        image.pixels.resize(bounds.cx * bounds.cy);
        Check(encoder.WriteFrame(image, 0, kMediaSecond / kVideoFps), "Encode selected dimensions");
        std::wstring recovery;
        Check(encoder.Finish(true, recovery), "Complete single-frame recording");
    }
    std::ofstream(path) << "original";
    {
        VideoEncoder encoder;
        Check(encoder.Open(path.wstring(), size, false), "Open abandoned session");
    }
    Require(std::distance(std::filesystem::directory_iterator(folder), std::filesystem::directory_iterator{}) == 1,
            "Abandoned recording left a file");
    Generate(path.wstring(), false, false);
    std::string text;
    std::ifstream(path) >> text;
    Require(text == "original", "Original file overwritten");
    for (bool audio : {false, true}) {
        Generate(path.wstring(), audio, true);
        Inspect(path.wstring(), audio);
    }
    CheckAudioSources(path.wstring());
    CheckSession(path.wstring(), false);
    CheckSession(path.wstring(), true);
    std::filesystem::remove(path);
    std::filesystem::remove(folder);
    MFShutdown();
    CoUninitialize();
    std::puts("Passed: H.264, AAC, silent MP4, orientation, timing, four synthetic input modes, AAC tones, failures, revoke and recovery.");
}
