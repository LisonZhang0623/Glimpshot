#pragma once

#include "screen_recording.h"

#include <functional>
#include <memory>
#include <mutex>
#include <string_view>
#include <vector>

namespace glimpshot::hongxian {

// Keep in sync with mcp/tools.go. The native side checks each permission even
// when the helper has already validated the request.
enum Permission : unsigned {
    Capture = 1, Window = 2, Ocr = 4, Color = 8, Pin = 16, History = 32, Annotate = 64,
    Gif = 128, Video = 256, SystemAudio = 512, Microphone = 1024, Pointer = 2048
};

struct Grant {
    RECT area{};
    unsigned permissions{};
    std::int64_t expires{}; // UTC milliseconds
    ULONGLONG deadline{};   // GetTickCount64
};

struct HistoryItem {
    std::wstring id;
    int width{}, height{};
    SYSTEMTIME time{};
};

struct Host {
    std::function<std::vector<HistoryItem>()> list;
    std::function<Image(const std::wstring&)> history;
    std::function<bool(Image)> pin;
    ScreenRecording::Capture capture{CaptureScreenRegion};
    RECT (*windowAt)(POINT){};
};

std::int64_t NowMs() noexcept;
std::wstring NewId();
RECT VisibleWindowAt(POINT point) noexcept;

struct Activity {
    std::wstring client, action;
    std::shared_ptr<ScreenRecording> recording;
    bool gif{};
    int pointerTarget{}; // 1 pause/resume, 2 stop
    ULONGLONG pointerUntil{};
};

// The worker owns all request data. Only a checked callback may cross into
// the Win32 thread for a pin or a live history read.
struct Live {
    const Grant grant;
    const Host host;
    std::atomic_bool revoked{}, connected{}, finished{}, busy{};
    std::atomic<HANDLE> peer{};
    std::mutex lock;
    std::function<void()> pending;
    Activity activity;
    std::wstring error;
    Live(Grant g, Host h) : grant(g), host(std::move(h)) {}
    ~Live() { if (const auto handle = peer.load()) CloseHandle(handle); }
    bool Active() const noexcept;
    void Pump();
    void Revoke() noexcept;
    Activity Snapshot();
};

class Tools {
public:
    Tools(Live& live, std::wstring session, std::wstring directory);
    ~Tools();
    Tools(const Tools&) = delete;
    Tools& operator=(const Tools&) = delete;
    std::string Dispatch(std::string_view line);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace glimpshot::hongxian
