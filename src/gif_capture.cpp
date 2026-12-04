#include "gif_capture.h"

#include "gif_encoder.h"

#include <commdlg.h>
#include <dwmapi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cwchar>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace glimpshot {
namespace {

constexpr wchar_t kWindowClass[] = L"GlimpshotGifCapture";
constexpr UINT_PTR kPollTimer = 1;
constexpr UINT kPollIntervalMs = 50;
constexpr ULONGLONG kCountdownMs = 1000;
constexpr ULONGLONG kRecordingMs = 10000;
constexpr ULONGLONG kSamplePeriodMs = 100;
constexpr std::size_t kMaxFrames = kRecordingMs / kSamplePeriodMs;
constexpr LONG kMaxWidth = 960;
constexpr LONG kMaxHeight = 540;
constexpr int kStop = 1;
constexpr int kSave = 2;
constexpr int kClose = 3;

enum class Phase { Countdown, Recording, Ready, Encoding };

struct SaveJob {
    ~SaveJob() {
        if (finished) CloseHandle(finished);
    }

    std::shared_ptr<const std::vector<GifFrame>> frames;
    std::wstring path;
    HANDLE finished{};
    std::atomic_bool saved{};
};

struct Session {
    ~Session() {
        if (font) DeleteObject(font);
    }

    RECT selection{};
    SIZE outputSize{};
    HWND window{};
    HWND status{};
    HWND stop{};
    HWND save{};
    HWND close{};
    HFONT font{};
    Phase phase{Phase::Countdown};
    bool choosingFile{};
    bool movingWindow{};
    ULONGLONG startAt{};
    ULONGLONG deadline{};
    ULONGLONG nextSampleAt{};
    unsigned firstFrameCs{};
    unsigned lastFrameCs{};
    unsigned durationCs{};
    std::shared_ptr<std::vector<GifFrame>> frames = std::make_shared<std::vector<GifFrame>>();
    std::shared_ptr<SaveJob> job;
};

std::shared_ptr<Session> activeSession;

SIZE OutputSize(RECT region) noexcept {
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

int Scale(HWND window, int value) {
    const auto dpi = GetDpiForWindow(window);
    return MulDiv(value, dpi ? static_cast<int>(dpi) : 96, 96);
}

RECT WorkArea(RECT region) {
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (GetMonitorInfoW(MonitorFromRect(&region, MONITOR_DEFAULTTONEAREST), &info)) return info.rcWork;
    RECT area{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0);
    return area;
}

POINT PanelPosition(RECT selection, RECT work, LONG width, LONG height) {
    constexpr LONG gap = 8;
    const LONG x = std::clamp(selection.left, work.left, work.right - width);
    const LONG y = std::clamp(selection.top, work.top, work.bottom - height);
    if (static_cast<std::int64_t>(selection.right) + gap + width <= work.right) return {selection.right + gap, y};
    if (static_cast<std::int64_t>(selection.left) - gap - width >= work.left) return {selection.left - gap - width, y};
    if (static_cast<std::int64_t>(selection.bottom) + gap + height <= work.bottom) return {x, selection.bottom + gap};
    if (static_cast<std::int64_t>(selection.top) - gap - height >= work.top) return {x, selection.top - gap - height};
    return {work.right - width, work.bottom - height};
}

void SetStatus(const Session& session, const wchar_t* text) {
    wchar_t current[160]{};
    GetWindowTextW(session.status, current, static_cast<int>(std::size(current)));
    if (std::wcscmp(current, text) != 0) SetWindowTextW(session.status, text);
}

void Layout(const Session& session) {
    RECT client{};
    GetClientRect(session.window, &client);
    const int margin = Scale(session.window, 10);
    const int statusHeight = Scale(session.window, 39);
    const int buttonHeight = Scale(session.window, 27);
    const int buttonY = margin + statusHeight + Scale(session.window, 4);
    const int buttonWidth = std::max(1, std::min(Scale(session.window, 104),
        (static_cast<int>(client.right) - 3 * margin) / 2));
    const int closeX = std::max(margin, static_cast<int>(client.right) - margin - buttonWidth);
    const int actionX = std::max(margin, closeX - margin - buttonWidth);
    MoveWindow(session.status, margin, margin, std::max(1L, client.right - 2 * margin), statusHeight, TRUE);
    MoveWindow(session.stop, actionX, buttonY, buttonWidth, buttonHeight, TRUE);
    MoveWindow(session.save, actionX, buttonY, buttonWidth, buttonHeight, TRUE);
    MoveWindow(session.close, closeX, buttonY, buttonWidth, buttonHeight, TRUE);
}

bool CreateControls(Session& session) {
    const auto instance = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(session.window, GWLP_HINSTANCE));
    const auto create = [&](const wchar_t* type, const wchar_t* text, DWORD style, int id) {
        return CreateWindowExW(0, type, text, WS_CHILD | style, 0, 0, 1, 1, session.window,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
    };
    session.status = create(L"STATIC", L"", WS_VISIBLE | SS_LEFT, 0);
    session.stop = create(L"BUTTON", L"停止录制", WS_VISIBLE | WS_DISABLED | BS_PUSHBUTTON, kStop);
    session.save = create(L"BUTTON", L"保存 GIF…", BS_PUSHBUTTON, kSave);
    session.close = create(L"BUTTON", L"取消", WS_VISIBLE | BS_PUSHBUTTON, kClose);
    return session.status && session.stop && session.save && session.close;
}

void SetControlFont(Session& session) {
    const HFONT font = CreateFontW(-Scale(session.window, 14), 0, 0, 0, FW_NORMAL,
        FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    for (HWND control : {session.status, session.stop, session.save, session.close}) {
        const auto handle = font ? static_cast<HGDIOBJ>(font) : GetStockObject(DEFAULT_GUI_FONT);
        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(handle), TRUE);
    }
    if (session.font) DeleteObject(session.font);
    session.font = font;
}

unsigned ElapsedCs(const Session& session, ULONGLONG timestamp) noexcept {
    return static_cast<unsigned>((std::clamp(timestamp, session.startAt, session.deadline) - session.startAt) / 10);
}

void RestorePanel(HWND window) {
    SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

void StoreFrame(Session& session) {
    const auto timestamp = GetTickCount64();
    if (session.phase != Phase::Recording || !session.window || timestamp >= session.deadline) return;
    auto image = CaptureScreenRegion(session.selection, session.outputSize);
    // A stalled capture must not extend the recording beyond its elapsed-time limit.
    if (session.phase != Phase::Recording || GetTickCount64() > session.deadline || image.Empty() ||
        image.width != session.outputSize.cx || image.height != session.outputSize.cy) return;
    auto& frames = *session.frames;
    const unsigned elapsed = ElapsedCs(session, timestamp);
    if (frames.empty()) {
        session.firstFrameCs = elapsed;
    } else {
        if (elapsed <= session.lastFrameCs || image.pixels == frames.back().image.pixels) return;
        frames.back().delayCs = elapsed - session.lastFrameCs;
    }
    frames.push_back({std::move(image), 1});
    session.lastFrameCs = elapsed;
}

void Sample(Session& session) {
    if (session.movingWindow || session.frames->size() >= kMaxFrames) return;
    RECT panel{}, overlap{};
    if (!GetWindowRect(session.window, &panel)) return;
    if (!IntersectRect(&overlap, &panel, &session.selection)) {
        StoreFrame(session);
        return;
    }
    POINT cursor{};
    if (!session.frames->empty() && GetCursorPos(&cursor) && PtInRect(&panel, cursor)) return;

    ShowWindow(session.window, SW_HIDE);
    struct RestoreOnReturn {
        HWND window;
        ~RestoreOnReturn() {
            if (IsWindow(window)) RestorePanel(window);
        }
    } restore{session.window};
    if (SUCCEEDED(DwmFlush())) {
        StoreFrame(session);
    } else {
        SetStatus(session, L"无法将控制窗排除在录制外。请拖到选区外。");
    }
}

void FinishRecording(Session& session, ULONGLONG timestamp, const wchar_t* reason = nullptr) {
    KillTimer(session.window, kPollTimer);
    session.phase = Phase::Ready;
    const auto style = GetWindowLongPtrW(session.window, GWL_EXSTYLE);
    SetWindowLongPtrW(session.window, GWL_EXSTYLE, style & ~static_cast<LONG_PTR>(WS_EX_NOACTIVATE));
    SetWindowPos(session.window, nullptr, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    ShowWindow(session.stop, SW_HIDE);
    ShowWindow(session.save, SW_SHOW);
    EnableWindow(session.save, !session.frames->empty());
    SetWindowTextW(session.close, L"关闭");
    if (session.frames->empty()) {
        SetStatus(session, reason ? reason : L"没有获得可保存的画面。请关闭后重新录制。");
        return;
    }
    auto& finalFrame = session.frames->back();
    finalFrame.delayCs = std::max(1u, ElapsedCs(session, timestamp) - session.lastFrameCs);
    session.durationCs = session.lastFrameCs - session.firstFrameCs + finalFrame.delayCs;
    wchar_t text[140]{};
    std::swprintf(text, std::size(text), L"%ls%u.%02u 秒 · %ld × %ld 像素",
        reason ? reason : L"录制完成。", session.durationCs / 100, session.durationCs % 100,
        session.outputSize.cx, session.outputSize.cy);
    SetStatus(session, text);
}

DWORD WINAPI SaveGif(void* data) {
    const std::unique_ptr<std::shared_ptr<SaveJob>> work(static_cast<std::shared_ptr<SaveJob>*>(data));
    auto& job = **work;
    try {
        job.saved.store(EncodeGif(*job.frames, job.path.c_str()), std::memory_order_release);
    } catch (...) {
    }
    SetEvent(job.finished);
    return 0;
}

void ChooseSavePath(Session& session) {
    if (session.phase != Phase::Ready || session.choosingFile || session.frames->empty()) return;

    std::array<wchar_t, 32768> path{};
    constexpr wchar_t filename[] = L"Glimpshot.gif";
    std::copy(std::begin(filename), std::end(filename), path.begin());
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = session.window;
    dialog.lpstrFilter = L"GIF 动图 (*.gif)\0*.gif\0\0";
    dialog.lpstrFile = path.data();
    dialog.nMaxFile = static_cast<DWORD>(path.size());
    dialog.lpstrDefExt = L"gif";
    dialog.Flags = OFN_EXPLORER | OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    session.choosingFile = true;
    const BOOL chosen = GetSaveFileNameW(&dialog);
    session.choosingFile = false;
    if (!session.window) return;
    if (!chosen) {
        if (CommDlgExtendedError()) SetStatus(session, L"无法打开保存窗口。请重试。");
        return;
    }
    const auto* extension = std::wcsrchr(path.data(), L'.');
    if (!extension || _wcsicmp(extension, L".gif") != 0) {
        SetStatus(session, L"请使用 .gif 扩展名保存录制。");
        return;
    }

    auto job = std::make_shared<SaveJob>();
    job->frames = session.frames;
    job->path = path.data();
    job->finished = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    auto work = std::make_unique<std::shared_ptr<SaveJob>>(job);
    if (!job->finished || !SetTimer(session.window, kPollTimer, kPollIntervalMs, nullptr) ||
        !QueueUserWorkItem(SaveGif, work.get(), WT_EXECUTELONGFUNCTION)) {
        KillTimer(session.window, kPollTimer);
        SetStatus(session, L"无法开始保存。请重试。");
        return;
    }
    work.release();
    session.job = std::move(job);
    session.phase = Phase::Encoding;
    EnableWindow(session.save, FALSE);
    EnableWindow(session.close, FALSE);
    SetStatus(session, L"正在编码并保存 GIF…");
}

bool Saving(const Session& session) noexcept {
    return session.choosingFile || session.phase == Phase::Encoding;
}

void Poll(Session& session) {
    if (session.phase == Phase::Encoding) {
        if (WaitForSingleObject(session.job->finished, 0) == WAIT_OBJECT_0) {
            const bool saved = session.job->saved.load(std::memory_order_acquire);
            session.job.reset();
            KillTimer(session.window, kPollTimer);
            session.phase = Phase::Ready;
            EnableWindow(session.save, TRUE);
            EnableWindow(session.close, TRUE);
            SetStatus(session, saved ? L"已保存 GIF。" : L"无法保存 GIF。请选择可写入的路径后重试。");
        }
        return;
    }
    if (session.phase == Phase::Ready) return;
    const auto now = GetTickCount64();
    if (now >= session.deadline) {
        FinishRecording(session, session.deadline);
        return;
    }
    if (now < session.startAt) return;
    if (session.phase == Phase::Countdown) {
        session.phase = Phase::Recording;
        EnableWindow(session.stop, TRUE);
    }
    wchar_t text[100]{};
    const auto elapsed = ElapsedCs(session, now);
    std::swprintf(text, std::size(text), L"录制中… %u.%u / 10 秒", elapsed / 100, elapsed / 10 % 10);
    SetStatus(session, text);
    if (now >= session.nextSampleAt) {
        session.nextSampleAt = session.startAt + ((now - session.startAt) / kSamplePeriodMs + 1) * kSamplePeriodMs;
        Sample(session);
    }
    if (session.phase == Phase::Recording && GetTickCount64() >= session.deadline) {
        FinishRecording(session, session.deadline);
    }
}

LRESULT CALLBACK GifWindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    const auto session = activeSession;
    if (message == WM_NCCREATE && session) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        if (create->lpCreateParams != session.get()) return FALSE;
        session->window = window;
    }
    if (!session || session->window != window) return DefWindowProcW(window, message, wParam, lParam);

    try {
        switch (message) {
        case WM_CREATE:
            return CreateControls(*session) ? 0 : -1;
        case WM_SIZE:
            if (session->status) Layout(*session);
            return 0;
        case WM_DPICHANGED: {
            const auto& position = *reinterpret_cast<const RECT*>(lParam);
            SetWindowPos(window, nullptr, position.left, position.top, position.right - position.left,
                position.bottom - position.top, SWP_NOZORDER | SWP_NOACTIVATE);
            SetControlFont(*session);
            Layout(*session);
            return 0;
        }
        case WM_MOUSEACTIVATE:
            if (session->phase == Phase::Countdown || session->phase == Phase::Recording) return MA_NOACTIVATE;
            break;
        case WM_ENTERSIZEMOVE:
            session->movingWindow = true;
            return 0;
        case WM_EXITSIZEMOVE:
            session->movingWindow = false;
            return 0;
        case WM_TIMER:
            if (wParam == kPollTimer) {
                Poll(*session);
                return 0;
            }
            break;
        case WM_COMMAND:
            switch (LOWORD(wParam)) {
            case kStop:
                if (session->phase == Phase::Recording) FinishRecording(*session, GetTickCount64());
                return 0;
            case kSave:
                ChooseSavePath(*session);
                return 0;
            case kClose:
                if (!Saving(*session)) DestroyWindow(window);
                return 0;
            }
            break;
        case WM_CLOSE:
            if (!Saving(*session)) DestroyWindow(window);
            return 0;
        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE && !Saving(*session)) {
                DestroyWindow(window);
                return 0;
            }
            break;
        case WM_DISPLAYCHANGE:
            if (session->phase == Phase::Countdown || session->phase == Phase::Recording) {
                FinishRecording(*session, GetTickCount64(), L"显示器布局变化，录制已停止。");
            }
            return 0;
        case WM_NCDESTROY:
            KillTimer(window, kPollTimer);
            session->window = nullptr;
            activeSession.reset();
            break;
        }
    } catch (...) {
        if (session->window && session->phase == Phase::Recording) {
            FinishRecording(*session, GetTickCount64(), L"采集失败，录制已停止。");
        } else if (session->window && session->phase == Phase::Ready) {
            SetStatus(*session, L"无法保存 GIF。请重试。");
        }
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

bool RegisterGifWindow(HINSTANCE instance) {
    WNDCLASSEXW type{};
    type.cbSize = sizeof(type);
    type.lpfnWndProc = GifWindowProc;
    type.hInstance = instance;
    type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    type.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
    type.lpszClassName = kWindowClass;
    return RegisterClassExW(&type) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

}  // namespace

bool StartGifCapture(HWND owner, RECT screenRegion) {
    const SIZE size = OutputSize(screenRegion);
    if (activeSession || !size.cx || !size.cy) return false;
    try {
        const HINSTANCE instance = GetModuleHandleW(nullptr);
        const RECT work = WorkArea(screenRegion);
        if (IsRectEmpty(&work) || !RegisterGifWindow(instance)) return false;

        auto session = std::make_shared<Session>();
        session->selection = screenRegion;
        session->outputSize = size;
        session->frames->reserve(kMaxFrames);
        activeSession = session;
        const HWND window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            kWindowClass, L"掠影 · GIF 录制", WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN,
            work.left, work.top, 1, 1, owner, nullptr, instance, session.get());
        if (!window) {
            activeSession.reset();
            return false;
        }
        const LONG width = std::min<LONG>(Scale(window, 420), work.right - work.left);
        const LONG height = std::min<LONG>(Scale(window, 126), work.bottom - work.top);
        const POINT position = PanelPosition(screenRegion, work, width, height);
        SetWindowPos(window, HWND_TOPMOST, position.x, position.y, width, height, SWP_NOACTIVATE);
        SetControlFont(*session);
        Layout(*session);
        SetStatus(*session, L"1 秒后开始录制。最长 10 秒，可随时停止。");
        session->startAt = GetTickCount64() + kCountdownMs;
        session->deadline = session->startAt + kRecordingMs;
        session->nextSampleAt = session->startAt;
        if (!SetTimer(window, kPollTimer, kPollIntervalMs, nullptr)) {
            DestroyWindow(window);
            return false;
        }
        ShowWindow(window, SW_SHOWNOACTIVATE);
        return true;
    } catch (...) {
        CloseGifCapture();
        activeSession.reset();
        return false;
    }
}

bool IsGifCaptureOpen() noexcept {
    return activeSession && activeSession->window;
}

bool IsGifSaveInProgress() noexcept {
    return activeSession && Saving(*activeSession);
}

void ActivateGifCapture() {
    if (!IsGifCaptureOpen()) return;
    const HWND window = activeSession->window;
    if (activeSession->phase == Phase::Countdown || activeSession->phase == Phase::Recording) {
        RestorePanel(window);
    } else {
        ShowWindow(window, SW_RESTORE);
        SetForegroundWindow(GetLastActivePopup(window));
    }
}

void CloseGifCapture() {
    const auto session = activeSession;
    if (!session || !session->window) return;
    DestroyWindow(session->window);
    if (session->job) {
        WaitForSingleObject(session->job->finished, INFINITE);
    }
}

}  // namespace glimpshot
