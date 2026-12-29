#include "screen_recording.h"

#include "recording_audio.h"

#include <objbase.h>

#include <algorithm>
#include <cwchar>

namespace glimpshot {
namespace {

using Tick = std::int64_t;
constexpr Tick kInterval = kMediaSecond / kVideoFps;
constexpr Tick kMixDelay = kMediaSecond / 10;

std::wstring AudioError(const wchar_t* device) {
    return std::wstring(L"无法采集") + device + L"。请检查默认设备和权限，或取消勾选该来源。";
}

std::wstring WriteError(const wchar_t* stage, HRESULT hr) {
    if (hr == HRESULT_FROM_WIN32(ERROR_DISK_FULL) || hr == HRESULT_FROM_WIN32(ERROR_HANDLE_DISK_FULL) ||
        hr == STG_E_MEDIUMFULL) {
        return std::wstring(stage) + L"。磁盘空间不足，请清理空间或更换保存位置后重试。";
    }
    wchar_t code[24]{};
    std::swprintf(code, std::size(code), L"（0x%08lX）", static_cast<unsigned long>(hr));
    return std::wstring(stage) + code + L"。请检查磁盘空间、写入权限和系统媒体组件。";
}

void Record(ScreenRecording& job, ScreenRecording::Capture capture) {
    const SIZE size = VideoOutputSize(job.region);
    if (job.StopRequested()) return;
    RecordingAudio audio(job.systemAudio, job.microphone);
    if (auto* device = audio.Open()) {
        job.problem = AudioError(device);
        return;
    }
    if (job.StopRequested()) return;
    VideoEncoder video;
    HRESULT hr = video.Open(job.path, size, job.systemAudio || job.microphone);
    if (FAILED(hr)) {
        job.problem = hr == HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND)
            ? L"缺少 Windows 媒体组件。请在系统可选功能中安装媒体功能包后重试。"
            : WriteError(L"无法创建 MP4", hr);
        return;
    }

    Tick position = 0;
    while (!job.StopRequested()) {
        if (job.durationLimit && position >= job.durationLimit) break;
        if (auto* device = audio.Start()) {
            job.problem = AudioError(device);
            break;
        }
        // Every resume creates a new mapping between QPC and the continuous
        // media timeline. Neither endpoint runs during a pause.
        const Tick origin = RecordingClock() - position;
        if (job.StopRequested()) {
            audio.Stop();
            break;
        }
        Tick frameStart = position;
        Tick nextFrame = position + kInterval;
        Image frame = capture(job.region, size, job.pointer);
        if (frame.Empty()) {
            audio.Stop();
            job.problem = L"无法获取选区画面，请检查显示器和选区。";
            break;
        }
        job.phase = RecordingPhase::Recording;
        Tick nextMix = position + kMixDelay;
        Tick lastActive = position;
        // A suspend/resume can advance QPC by hours before the main thread
        // handles the power notification. Never encode that gap as silence.
        const auto clock = [&] {
            const Tick now = RecordingClock() - origin;
            if (now - lastActive > 2 * kMediaSecond) {
                job.stop = true;
                job.problem = L"录制长时间中断，已停止采集。";
                return lastActive;
            }
            return lastActive = now;
        };
        while (!job.StopRequested() && !job.pause) {
            const auto now = clock();
            if (job.durationLimit && now >= job.durationLimit) {
                job.stop = true;
                break;
            }
            if (job.StopRequested()) break;
            if (auto* device = audio.Poll(origin)) {
                job.problem = AudioError(device);
                break;
            }
            job.elapsed = now;
            if (now >= nextFrame) {
                if (job.StopRequested()) break;
                auto next = capture(job.region, size, job.pointer);
                if (next.Empty()) {
                    job.problem = L"无法继续采集当前选区。";
                    break;
                }
                // Hold only the previous frame to set its actual duration.
                // When a capture is slow, skip missed deadlines rather than
                // encoding a backlog of frames with stale timestamps.
                hr = video.WriteFrame(frame, frameStart, now);
                if (FAILED(hr)) break;
                frame = std::move(next);
                frameStart = now;
                nextFrame += ((now - nextFrame) / kInterval + 1) * kInterval;
            }
            if (now >= nextMix) {
                hr = audio.WriteUntil(video, now - kMixDelay);
                if (FAILED(hr)) break;
                nextMix = now + kMediaSecond / 50;
            }
            if (RecordingClock() - origin < nextFrame) Sleep(5);
        }

        // Drain just the captured interval. A stalled device must not silence
        // or discard a recording that was otherwise successful.
        auto end = std::max(clock(), frameStart + kMediaSecond / 100);
        if (job.durationLimit) end = std::min(end, job.durationLimit);
        if (job.problem.empty() && (!job.permitted || job.permitted())) {
            if (const auto* device = audio.Poll(origin)) job.problem = AudioError(device);
        }
        audio.Stop();
        if (SUCCEEDED(hr)) hr = video.WriteFrame(frame, frameStart, end);
        if (SUCCEEDED(hr)) hr = audio.WriteUntil(video, end);
        if (FAILED(hr)) {
            job.problem = WriteError(L"录屏写入失败", hr);
            return;
        }
        job.elapsed = position = end;
        if (!job.problem.empty() || job.StopRequested()) break;
        job.phase = RecordingPhase::Paused;
        while (!job.StopRequested() && job.pause) Sleep(15);
    }
    job.phase = RecordingPhase::Finishing;
    if (!position) return;
    hr = video.Finish(job.overwrite, job.recovery);
    if (SUCCEEDED(hr)) {
        job.saved = true;
    } else if (!job.recovery.empty()) {
        job.problem = L"无法写入目标文件。视频已另存到\n" + job.recovery;
    } else {
        job.problem = WriteError(L"无法完成 MP4 封装", hr);
    }
}

} // namespace

void ScreenRecording::Run(Capture capture) noexcept {
    const auto hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    try {
        if (SUCCEEDED(hr)) Record(*this, capture);
        else problem = L"无法初始化录屏线程。";
    } catch (...) {
        // The encoder releases the temporary file during stack unwinding.
        saved = false;
    }
    if (SUCCEEDED(hr)) CoUninitialize();
    phase = RecordingPhase::Done;
}

} // namespace glimpshot
