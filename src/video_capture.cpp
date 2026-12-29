#include "video_capture.h"

#include "recording_panel.h"
#include "resources.h"
#include "screen_recording.h"

#include <commdlg.h>
#include <shlobj.h>
#include <wtsapi32.h>

#include <array>
#include <cwchar>
#include <thread>

namespace glimpshot {
namespace {

constexpr UINT_PTR kTimer = 1;

struct Panel {
    HWND window{};
    RECT region{};
    std::unique_ptr<ScreenRecording> job;
    std::thread worker;
    ULONGLONG startAt{};
    bool choosing{}, interrupted{};
    bool excluded{}, registered{};

    ~Panel() {
        if (worker.joinable()) {
            job->stop = true;
            worker.join();
        }
    }
};

std::shared_ptr<Panel> active;

void SetLabel(HWND window, int control, const wchar_t* label) {
    wchar_t text[160]{};
    GetDlgItemTextW(window, control, text, static_cast<int>(std::size(text)));
    if (std::wcscmp(text, label)) SetDlgItemTextW(window, control, label);
}

void SetInputs(HWND window, bool enabled) {
    for (const int control : {IDC_VIDEO_SYSTEM, IDC_VIDEO_MIC, IDC_VIDEO_POINTER}) {
        EnableWindow(GetDlgItem(window, control), enabled);
    }
}

void PauseControls(HWND window, bool recording) {
    ShowWindow(GetDlgItem(window, IDC_VIDEO_PAUSE), recording ? SW_SHOW : SW_HIDE);
    ShowWindow(GetDlgItem(window, IDCANCEL), recording ? SW_HIDE : SW_SHOW);
}

void Setup(Panel& panel) {
    const auto window = panel.window;
    const auto size = VideoOutputSize(panel.region);
    wchar_t line[100]{};
    std::swprintf(line, std::size(line), L"MP4    ·    %ld × %ld    ·    最高 %u 帧/秒", size.cx, size.cy, kVideoFps);
    SetLabel(window, IDC_VIDEO_STATUS, line);
    SetLabel(window, IDC_VIDEO_NOTE, L"录制选区内的实时画面，不含截图标注和遮挡。\n系统声音包含默认播放设备上所有应用的声音。");
    SetInputs(window, true);
    PauseControls(window, false);
    SetLabel(window, IDOK, L"开始录制…");
    EnableWindow(GetDlgItem(window, IDOK), TRUE);
    panel.job.reset();
    panel.interrupted = false;
    panel.startAt = 0;
}

void Warn(HWND window, const wchar_t* text) {
    MessageBoxW(window, text, L"掠影 · 录屏", MB_OK | MB_ICONWARNING);
}

bool PanelOverlaps(const Panel& panel) {
    RECT bounds{}, overlap{};
    return !GetWindowRect(panel.window, &bounds) || IntersectRect(&overlap, &bounds, &panel.region);
}

void ChooseDestination(Panel& panel) {
    if (panel.choosing || panel.job) return;
    const auto window = panel.window;
    std::array<wchar_t, 32768> path{};
    SYSTEMTIME now{};
    GetLocalTime(&now);
    std::swprintf(path.data(), path.size(), L"Glimpshot-%04u%02u%02u-%02u%02u%02u.mp4",
                  now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = window;
    dialog.lpstrTitle = L"选择录屏保存位置";
    dialog.lpstrFile = path.data();
    dialog.nMaxFile = static_cast<DWORD>(path.size());
    dialog.lpstrFilter = L"MP4 视频 (*.mp4)\0*.mp4\0\0";
    dialog.lpstrDefExt = L"mp4";
    dialog.Flags = OFN_EXPLORER | OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST;
    panel.choosing = true;
    const auto selected = GetSaveFileNameW(&dialog);
    panel.choosing = false;
    if (!panel.window) return;
    if (panel.interrupted) {
        DestroyWindow(window);
        return;
    }
    if (!selected) {
        if (CommDlgExtendedError()) Warn(window, L"无法打开保存窗口，请重试。");
        return;
    }
    const auto* ext = std::wcsrchr(path.data(), L'.');
    if (!ext || _wcsicmp(ext, L".mp4")) {
        Warn(window, L"请使用 .mp4 扩展名。");
        return;
    }
    panel.excluded = SetWindowDisplayAffinity(window, WDA_EXCLUDEFROMCAPTURE) != FALSE;
    if (!panel.excluded && PanelOverlaps(panel)) {
        Warn(window, L"系统无法从画面中排除录屏面板。请把面板拖到选区外再试。");
        return;
    }

    auto job = std::make_unique<ScreenRecording>();
    job->region = panel.region;
    job->path = path.data();
    job->overwrite = GetFileAttributesW(path.data()) != INVALID_FILE_ATTRIBUTES;
    job->systemAudio = IsDlgButtonChecked(window, IDC_VIDEO_SYSTEM) == BST_CHECKED;
    job->microphone = IsDlgButtonChecked(window, IDC_VIDEO_MIC) == BST_CHECKED;
    job->pointer = IsDlgButtonChecked(window, IDC_VIDEO_POINTER) == BST_CHECKED;
    if (!SetTimer(window, kTimer, 80, nullptr)) {
        Warn(window, L"无法启动录屏计时器。");
        return;
    }
    SetInputs(window, false);
    panel.job = std::move(job);
    panel.startAt = GetTickCount64() + 2000;
    EnableWindow(GetDlgItem(window, IDOK), FALSE);
    SetLabel(window, IDC_VIDEO_STATUS, L"2 秒后开始录制");
    SetLabel(window, IDC_VIDEO_NOTE, L"请切换到要录制的内容。倒计时内可以取消。");
}

void Reveal(const Panel& panel) {
    const auto& path = panel.job->recovery.empty() ? panel.job->path : panel.job->recovery;
    auto* item = ILCreateFromPathW(path.c_str());
    const auto hr = item ? SHOpenFolderAndSelectItems(item, 0, nullptr, 0) : E_FAIL;
    CoTaskMemFree(item);
    if (FAILED(hr)) MessageBoxW(panel.window, path.c_str(), L"录屏保存位置", MB_OK | MB_ICONINFORMATION);
}

void UpdateTime(HWND window, const wchar_t* caption, std::int64_t elapsed) {
    const auto seconds = static_cast<unsigned>(elapsed / kMediaSecond);
    wchar_t text[100]{};
    std::swprintf(text, std::size(text), L"%ls    ·    %02u:%02u:%02u", caption, seconds / 3600,
                  seconds / 60 % 60, seconds % 60);
    SetLabel(window, IDC_VIDEO_STATUS, text);
}

void Complete(Panel& panel) {
    const auto window = panel.window;
    KillTimer(window, kTimer);
    panel.worker.join();
    SetWindowDisplayAffinity(window, WDA_NONE);
    const auto& job = *panel.job;
    if (job.saved || !job.recovery.empty()) {
        PauseControls(window, false);
        UpdateTime(window, panel.interrupted ? L"录制中断，视频已保存" : L"已保存视频", job.elapsed);
        SetLabel(window, IDOK, L"打开位置");
        SetLabel(window, IDCANCEL, L"关闭");
        SetLabel(window, IDC_VIDEO_NOTE, job.recovery.empty() ? job.path.c_str() : job.recovery.c_str());
        EnableWindow(GetDlgItem(window, IDOK), TRUE);
        if (!job.problem.empty()) Warn(window, (job.saved ? L"已保存中断前的内容。\n" + job.problem : job.problem).c_str());
    } else {
        const auto problem = job.problem;
        const bool stopped = job.stop;
        Setup(panel);
        if (!problem.empty()) Warn(window, problem.c_str());
        else if (!stopped) Warn(window, L"录屏失败，请重试。");
    }
}

void Poll(Panel& panel) {
    if (!panel.job) return;
    const auto window = panel.window;
    auto& job = *panel.job;
    if (panel.startAt) {
        const auto now = GetTickCount64();
        if (now < panel.startAt) {
            if (panel.startAt - now <= 1000) SetLabel(window, IDC_VIDEO_STATUS, L"1 秒后开始录制");
            return;
        }
        panel.startAt = 0;
        PauseControls(window, true);
        EnableWindow(GetDlgItem(window, IDC_VIDEO_PAUSE), FALSE);
        SetLabel(window, IDOK, L"停止并保存");
        EnableWindow(GetDlgItem(window, IDOK), TRUE);
        SetLabel(window, IDC_VIDEO_NOTE,
                 job.systemAudio && job.microphone ? L"正在使用默认播放设备和麦克风，两路声音混为一轨。" :
                 job.systemAudio ? L"声音来自默认播放设备。" :
                 job.microphone ? L"声音来自默认麦克风。" : L"仅录制画面。");
        try {
            panel.worker = std::thread([task = panel.job.get()] { task->Run(); });
        } catch (...) {
            KillTimer(window, kTimer);
            SetWindowDisplayAffinity(window, WDA_NONE);
            Setup(panel);
            Warn(window, L"无法启动录制线程。");
            return;
        }
    }
    if (!panel.worker.joinable()) return;
    const auto phase = job.phase.load();
    if (phase == RecordingPhase::Done) {
        Complete(panel);
        return;
    }
    if (!panel.excluded && PanelOverlaps(panel)) {
        panel.interrupted = true;
        job.stop = true;
    }
    if (job.stop || phase == RecordingPhase::Finishing) {
        SetLabel(window, IDC_VIDEO_STATUS, L"正在保存 MP4…");
        EnableWindow(GetDlgItem(window, IDOK), FALSE);
        EnableWindow(GetDlgItem(window, IDC_VIDEO_PAUSE), FALSE);
    } else if (phase == RecordingPhase::Starting) {
        SetLabel(window, IDC_VIDEO_STATUS, L"正在准备录制…");
    } else {
        const bool paused = phase == RecordingPhase::Paused;
        UpdateTime(window, paused ? L"已暂停" : L"录制中", job.elapsed);
        SetLabel(window, IDC_VIDEO_PAUSE, paused ? L"继续" : L"暂停");
        EnableWindow(GetDlgItem(window, IDC_VIDEO_PAUSE), job.pause == paused);
    }
}

void Interrupt(Panel& panel) {
    if (panel.job && !panel.worker.joinable() && !panel.startAt) return;
    panel.interrupted = true;
    if (panel.worker.joinable()) panel.job->stop = true;
    else if (!panel.choosing) DestroyWindow(panel.window);
}

INT_PTR CALLBACK VideoDialog(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    const auto panel = active;
    if (!panel) return FALSE;
    if (message == WM_INITDIALOG) {
        if (panel.get() != reinterpret_cast<Panel*>(lParam)) return FALSE;
        panel->window = window;
        panel->registered = WTSRegisterSessionNotification(window, NOTIFY_FOR_THIS_SESSION) != FALSE;
        CheckDlgButton(window, IDC_VIDEO_POINTER, BST_CHECKED);
        Setup(*panel);
        return TRUE;
    }
    if (window != panel->window) return FALSE;
    try {
        switch (message) {
        case WM_TIMER:
            if (wParam == kTimer) Poll(*panel);
            return TRUE;
        case WM_COMMAND:
            switch (LOWORD(wParam)) {
            case IDOK:
                if (panel->worker.joinable()) StopVideoCapture();
                else if (!panel->job) ChooseDestination(*panel);
                else if (!panel->startAt) Reveal(*panel);
                return TRUE;
            case IDC_VIDEO_PAUSE:
                if (CanStopVideoCapture()) {
                    auto& job = *panel->job;
                    job.pause = !job.pause;
                    EnableWindow(GetDlgItem(window, IDC_VIDEO_PAUSE), FALSE);
                }
                return TRUE;
            case IDCANCEL:
                SendMessageW(window, WM_CLOSE, 0, 0);
                return TRUE;
            }
            break;
        case WM_CLOSE:
            if (panel->worker.joinable()) StopVideoCapture();
            else if (!panel->choosing) DestroyWindow(window);
            return TRUE;
        case WM_DISPLAYCHANGE:
            Interrupt(*panel);
            return TRUE;
        case WM_WTSSESSION_CHANGE:
            if (wParam == WTS_SESSION_LOCK || wParam == WTS_REMOTE_DISCONNECT ||
                wParam == WTS_CONSOLE_DISCONNECT) Interrupt(*panel);
            return TRUE;
        case WM_POWERBROADCAST:
            if (wParam == PBT_APMSUSPEND) Interrupt(*panel);
            return TRUE;
        case WM_NCDESTROY:
            KillTimer(window, kTimer);
            if (panel->registered) WTSUnRegisterSessionNotification(window);
            if (panel->job) panel->job->stop = true;
            panel->window = nullptr;
            active.reset();
            break;
        }
    } catch (...) {
        if (panel->worker.joinable()) panel->job->stop = true;
        else DestroyWindow(window);
        return TRUE;
    }
    return FALSE;
}
} // namespace

bool StartVideoCapture(HWND owner, RECT region) {
    if (active || !VideoOutputSize(region).cx) return false;
    const RECT work = RecordingWorkArea(region);
    if (IsRectEmpty(&work)) return false;
    auto panel = std::make_shared<Panel>();
    panel->region = region;
    active = panel;
    const HWND window = CreateDialogParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_VIDEO_CAPTURE), owner,
                                          VideoDialog, reinterpret_cast<LPARAM>(panel.get()));
    if (!window) {
        active.reset();
        return false;
    }
    SetWindowPos(window, HWND_TOPMOST, work.left, work.top, 0, 0, SWP_NOACTIVATE | SWP_NOSIZE);
    RECT bounds{};
    GetWindowRect(window, &bounds);
    const auto pos = RecordingPanelPosition(region, work, bounds.right - bounds.left, bounds.bottom - bounds.top);
    SetWindowPos(window, HWND_TOPMOST, pos.x, pos.y, 0, 0, SWP_NOSIZE | SWP_SHOWWINDOW);
    SetForegroundWindow(window);
    return true;
}

bool IsVideoCaptureOpen() noexcept {
    return active && active->window;
}

bool IsVideoBusy() noexcept {
    return active && (active->choosing || active->startAt || active->worker.joinable());
}

bool CanStopVideoCapture() noexcept {
    return active && active->worker.joinable() && !active->job->stop && active->job->phase < RecordingPhase::Finishing;
}

void ActivateVideoCapture() {
    if (IsVideoCaptureOpen()) SetForegroundWindow(GetLastActivePopup(active->window));
}

void StopVideoCapture() {
    if (CanStopVideoCapture()) active->job->stop = true;
}

void CloseVideoCapture() {
    if (IsVideoCaptureOpen()) DestroyWindow(active->window);
}

bool HandleVideoDialogMessage(MSG& message) {
    return IsVideoCaptureOpen() && IsDialogMessageW(active->window, &message);
}

} // namespace glimpshot
