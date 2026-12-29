#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <strsafe.h>
#include <windowsx.h>

#include <algorithm>
#include <array>
#include <cwchar>
#include <deque>
#include <string>
#include <utility>

#include "capture_overlay.h"
#include "gif_capture.h"
#include "hongxian_dialog.h"
#include "image.h"
#include "pin_window.h"
#include "resources.h"
#include "scroll_capture.h"
#include "toolbar_dialog.h"
#include "update_check.h"
#include "video_capture.h"

namespace glimpshot {
namespace {

constexpr wchar_t kName[] = L"掠影 Glimpshot";
constexpr wchar_t kWindowClass[] = L"Glimpshot.Controller";
constexpr UINT kTrayMessage = WM_APP + 1;
constexpr UINT kUpdateMessage = WM_APP + 2;
constexpr UINT kTrayIcon = 1;
constexpr UINT_PTR kCaptureDelayTimer = 1;
constexpr int kFirstHotkey = 100;
constexpr int kRestartExit = 2;
constexpr WORD kShortcutFlags = HOTKEYF_SHIFT | HOTKEYF_CONTROL | HOTKEYF_ALT;
constexpr wchar_t kHelpPage[] = L"https://github.com/LisonZhang0623/Glimpshot#操作流程";
constexpr wchar_t kReleasesPage[] = L"https://github.com/LisonZhang0623/Glimpshot/releases/latest";
constexpr UINT kHistoryFirst = 300;
constexpr UINT kPinGroupFirst = 400;
constexpr std::size_t kHistoryLimit = 8;
constexpr std::size_t kHistoryPixelLimit = 64 * 1024 * 1024 / sizeof(std::uint32_t);

enum Command : UINT {
    Capture = 200,
    PinClipboard,
    CaptureAndCopy,
    CaptureFixedSize,
    TogglePins,
    CyclePins,
    NewPinGroup,
    RestorePins,
    ClosePins,
    ClearHistory,
    ToggleShortcuts,
    Preferences,
    Help,
    CheckUpdates,
    About,
    Restart,
    Exit,
    CaptureText,
    DeletePinGroup,
    CapturePrevious,
    PickScreenColor,
    CaptureScrolling,
    CaptureInThreeSeconds,
    CaptureInFiveSeconds,
    CancelDelayedCapture,
    RestoreClosed,
    CaptureGif,
    CaptureVideo,
    StopVideo,
    HongXian,
    StopHongXian,
};

struct Shortcut {
    Command command;
    int control;
    WORD defaultKey;
};

constexpr std::array kShortcuts{
    Shortcut{Capture, IDC_SCREENSHOT_HOTKEY, VK_F1},
    Shortcut{PinClipboard, IDC_PIN_HOTKEY, VK_F3},
    Shortcut{CaptureAndCopy, IDC_AUTO_COPY_HOTKEY, MAKEWORD(VK_F1, HOTKEYF_CONTROL)},
    Shortcut{CaptureFixedSize, IDC_FIXED_CAPTURE_HOTKEY, MAKEWORD(VK_F1, HOTKEYF_SHIFT)},
    Shortcut{TogglePins, IDC_TOGGLE_PINS_HOTKEY, MAKEWORD(VK_F3, HOTKEYF_SHIFT)},
    Shortcut{CyclePins, IDC_CYCLE_PINS_HOTKEY, MAKEWORD(VK_F3, HOTKEYF_CONTROL)},
    Shortcut{CapturePrevious, IDC_REPEAT_HOTKEY, MAKEWORD(VK_F1, HOTKEYF_CONTROL | HOTKEYF_SHIFT)},
};
using ShortcutValues = std::array<WORD, kShortcuts.size()>;

struct Hotkey {
    WORD value{};
    int id{};
};

struct CaptureRecord {
    Image image;
    SYSTEMTIME time;
    std::wstring id;
};

std::deque<CaptureRecord> capturedImages;
bool historyEnabled = true;

void RememberCapture(const Image& image) {
    if (!historyEnabled || image.Empty() || image.pixels.size() > kHistoryPixelLimit) return;
    try {
        SYSTEMTIME time{};
        GetLocalTime(&time);
        capturedImages.push_front({image, time, hongxian::NewId()});
        std::size_t pixels = 0;
        for (auto it = capturedImages.begin(); it != capturedImages.end(); ++it) {
            pixels += it->image.pixels.size();
            if (pixels > kHistoryPixelLimit ||
                static_cast<std::size_t>(it - capturedImages.begin()) >= kHistoryLimit) {
                capturedImages.erase(it, capturedImages.end());
                break;
            }
        }
    } catch (...) {
        // History is optional. A failure to keep a copy does not fail the screenshot.
    }
}

constexpr WORD NormalizeKey(WORD key)
{
    return static_cast<WORD>(key & (0xff | (kShortcutFlags << 8)));
}

bool ValidKey(WORD value)
{
    const BYTE key = LOBYTE(value);
    return key != 0 && key != VK_F12 &&
        (HIBYTE(value) != 0 || (key >= VK_F1 && key <= VK_F24));
}

bool ValidShortcuts(const ShortcutValues& values) {
    for (auto it = values.begin(); it != values.end(); ++it) {
        if (*it && (!ValidKey(*it) || std::find(values.begin(), it, *it) != it)) return false;
    }
    return true;
}

LRESULT CALLBACK ShortcutFieldProc(HWND field, UINT message, WPARAM wParam, LPARAM lParam,
                                   UINT_PTR, DWORD_PTR) {
    if (message == WM_KEYDOWN && (wParam == VK_DELETE || wParam == VK_BACK) &&
        GetKeyState(VK_CONTROL) >= 0 && GetKeyState(VK_SHIFT) >= 0 && GetKeyState(VK_MENU) >= 0) {
        SendMessageW(field, HKM_SETHOTKEY, 0, 0);
        return 0;
    }
    return DefSubclassProc(field, message, wParam, lParam);
}

bool ReadShortcutValues(const wchar_t* saved, ShortcutValues& values) {
    const auto count = static_cast<std::size_t>(std::count(saved, saved + std::wcslen(saved), L',')) + 1;
    constexpr std::size_t previousCount = 6;
    if (count != values.size() && count != previousCount) return false;
    for (std::size_t i = 0; i < count; ++i) {
        wchar_t* end = nullptr;
        const auto key = std::wcstoul(saved, &end, 10);
        const wchar_t separator = i + 1 == count ? L'\0' : L',';
        if (end == saved || *end != separator || key > 0xffff) return false;
        values[i] = static_cast<WORD>(key);
        if (NormalizeKey(values[i]) != values[i]) return false;
        saved = end + 1;
    }
    if (count == previousCount) {
        const auto key = kShortcuts.back().defaultKey;
        const auto last = values.end() - 1;
        values.back() = std::find(values.begin(), last, key) == last ? key : 0;
    }
    return ValidShortcuts(values);
}

UINT PackedKeys(WORD capture, WORD pin)
{
    return MAKELONG(capture, pin);
}

UINT Modifiers(WORD value)
{
    const BYTE flags = HIBYTE(value);
    UINT result = MOD_NOREPEAT;
    if (flags & HOTKEYF_SHIFT) result |= MOD_SHIFT;
    if (flags & HOTKEYF_CONTROL) result |= MOD_CONTROL;
    if (flags & HOTKEYF_ALT) result |= MOD_ALT;
    return result;
}

std::wstring KeyName(WORD value)
{
    std::wstring name;
    const BYTE flags = HIBYTE(value);
    if (flags & HOTKEYF_CONTROL) name += L"Ctrl+";
    if (flags & HOTKEYF_ALT) name += L"Alt+";
    if (flags & HOTKEYF_SHIFT) name += L"Shift+";

    const UINT scan = MapVirtualKeyW(LOBYTE(value), MAPVK_VK_TO_VSC_EX);
    const LONG scanParameter = static_cast<LONG>((scan & 0xff) << 16) |
        ((scan >> 8) != 0 ? (1L << 24) : 0);
    wchar_t keyName[64]{};
    if (GetKeyNameTextW(scanParameter, keyName, ARRAYSIZE(keyName)) > 0) {
        name += keyName;
    } else {
        name += L"VK " + std::to_wstring(LOBYTE(value));
    }
    return name;
}

std::wstring LocalSettingsDirectory()
{
    PWSTR path{};
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &path))) {
        return {};
    }
    std::wstring directory(path);
    CoTaskMemFree(path);
    directory += L"\\Glimpshot";
    return directory;
}

bool PinFromCapture(Image image)
{
    return ShowPinWindow(GetModuleHandleW(nullptr), std::move(image));
}

hongxian::Host CollaborationHost() {
    hongxian::Host host;
    host.pin = PinFromCapture;
    host.list = [] {
        std::vector<hongxian::HistoryItem> items;
        if (!historyEnabled) return items;
        for (const auto& item : capturedImages) {
            if (!item.id.empty()) items.push_back({item.id,item.image.width,item.image.height,item.time});
        }
        return items;
    };
    host.history = [](const std::wstring& id) -> Image {
        if (historyEnabled && !id.empty()) {
            for (const auto& item : capturedImages) if (item.id == id) return item.image;
        }
        return {};
    };
    return host;
}

class Application {
public:
    explicit Application(HINSTANCE instance) : instance_(instance) {}
    int Run();

private:
    struct PreferencesEdit {
        Application& app;
        ToolbarLayout toolbar;
    };

    static LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
    static INT_PTR CALLBACK PreferencesDialog(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam);

    LRESULT OnMessage(UINT message, WPARAM wParam, LPARAM lParam);
    void RunCommand(UINT command);
    void StartCapture(CaptureMode mode);
    void ScheduleCapture(unsigned seconds);
    void CancelCaptureTimer();
    void ShowTrayMenu(POINT cursor);
    void ShowMessage(const wchar_t* message, UINT icon = MB_ICONWARNING) const;
    void OpenPage(const wchar_t* url) const;
    std::wstring ShortcutLabel(Command command, const wchar_t* label) const;
    void AppendHistoryMenu(HMENU menu) const;
    void AppendPinMenu(HMENU menu) const;
    bool InstallTrayIcon();
    void NotifyHotkeyProblems() const;
    void LoadPreferences();
    void RegisterShortcuts();
    const wchar_t* SavePreferences(const ShortcutValues& values, bool magnifier, bool history,
                                   const ToolbarLayout& toolbar);
    void ReleaseShortcuts();

    HINSTANCE instance_{};
    HWND window_{};
    UINT taskbarCreated_{};
    HICON icon_{};
    bool modernTray_{};
    bool trayInstalled_{};
    bool trayMenuOpen_{};
    bool editingPreferences_{};
    bool shortcutsEnabled_{true};
    bool showMagnifierInitially_{};
    bool checkingUpdates_{};
    bool restart_{};
    ULONGLONG captureDue_{};
    ToolbarLayout toolbar_{kDefaultToolbarLayout};
    std::array<Hotkey, kShortcuts.size()> hotkeys_{};
    std::wstring settingsDirectory_;
};

int Application::Run()
{
    const INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_HOTKEY_CLASS | ICC_LISTVIEW_CLASSES};
    InitCommonControlsEx(&controls);
    taskbarCreated_ = RegisterWindowMessageW(L"TaskbarCreated");
    settingsDirectory_ = LocalSettingsDirectory();
    icon_ = LoadIconW(instance_, MAKEINTRESOURCEW(IDI_GLIMPSHOT));
    if (!icon_) icon_ = LoadIconW(nullptr, IDI_APPLICATION);

    WNDCLASSW controller{};
    controller.lpfnWndProc = WindowProc;
    controller.hInstance = instance_;
    controller.hIcon = icon_;
    controller.lpszClassName = kWindowClass;
    if (!RegisterClassW(&controller) || !CreateWindowExW(
            WS_EX_TOOLWINDOW, kWindowClass, kName, WS_OVERLAPPED, 0, 0, 0, 0,
            nullptr, nullptr, instance_, this)) {
        ShowMessage(L"无法创建掠影的后台窗口。");
        return 1;
    }
    if (!InstallTrayIcon()) {
        ShowMessage(L"无法创建系统托盘图标。请在 Windows 桌面会话中运行掠影。");
        DestroyWindow(window_);
        return 1;
    }
    LoadPreferences();
    NotifyHotkeyProblems();

    MSG message{};
    BOOL result{};
    while ((result = GetMessageW(&message, nullptr, 0, 0)) > 0) {
        if (HandleVideoDialogMessage(message) || hongxian::HandleMessage(message)) continue;
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return result == 0 ? static_cast<int>(message.wParam) : 1;
}

LRESULT CALLBACK Application::WindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    auto* app = reinterpret_cast<Application*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
        app = static_cast<Application*>(create->lpCreateParams);
        app->window_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
    }
    return app ? app->OnMessage(message, wParam, lParam) : DefWindowProcW(window, message, wParam, lParam);
}

LRESULT Application::OnMessage(UINT message, WPARAM wParam, LPARAM lParam)
{
    if (taskbarCreated_ && message == taskbarCreated_) {
        InstallTrayIcon();
        return 0;
    }
    switch (message) {
    case kTrayMessage: {
        const UINT notification = LOWORD(lParam);
        const auto menuEvent = static_cast<UINT>(modernTray_ ? WM_CONTEXTMENU : WM_RBUTTONUP);
        const auto selectEvent = static_cast<UINT>(modernTray_ ? NIN_SELECT : WM_LBUTTONUP);
        if (notification == menuEvent) {
            POINT cursor{GET_X_LPARAM(wParam), GET_Y_LPARAM(wParam)};
            if (!modernTray_ || (cursor.x == -1 && cursor.y == -1)) GetCursorPos(&cursor);
            ShowTrayMenu(cursor);
        } else if (!editingPreferences_ &&
                   (notification == selectEvent || notification == NIN_KEYSELECT)) {
            PostMessageW(window_, WM_COMMAND, Capture, 0);
        }
        return 0;
    }
    case WM_HOTKEY: {
        if (trayMenuOpen_) return 0;
        for (std::size_t i = 0; i < hotkeys_.size(); ++i) {
            const auto& hotkey = hotkeys_[i];
            if (!hotkey.id || wParam != static_cast<WPARAM>(hotkey.id)) continue;
            if (!editingPreferences_) {
                RunCommand(kShortcuts[i].command);
            } else if (HWND field = GetFocus()) {
                const int control = GetDlgCtrlID(field);
                if (std::any_of(kShortcuts.begin(), kShortcuts.end(),
                        [control](const Shortcut& key) { return key.control == control; })) {
                    SendMessageW(field, HKM_SETHOTKEY, hotkey.value, 0);
                }
            }
            break;
        }
        return 0;
    }
    case WM_COMMAND:
        if (!editingPreferences_) RunCommand(LOWORD(wParam));
        return 0;
    case WM_TIMER:
        if (wParam == kCaptureDelayTimer && captureDue_ && GetTickCount64() >= captureDue_ && !trayMenuOpen_) {
            CancelCaptureTimer();
            if (!editingPreferences_ && !IsCaptureOverlayOpen() && !IsScrollCaptureOpen() &&
                !IsGifCaptureOpen() && !IsVideoCaptureOpen() && !hongxian::RecordingActive()) {
                StartCapture(CaptureMode::Annotate);
            }
        }
        return 0;
    case kUpdateMessage:
        if (checkingUpdates_) {
            checkingUpdates_ = false;
            const auto result = static_cast<UpdateResult>(wParam);
            if (result == UpdateResult::Current) {
                ShowMessage(L"未发现更新的正式版。", MB_ICONINFORMATION);
            } else if (MessageBoxW(window_, result == UpdateResult::Available
                           ? L"发现新的正式版。打开下载页？"
                           : L"暂时无法检查更新。打开发布页？",
                       kName, MB_YESNO | MB_ICONINFORMATION) == IDYES) {
                OpenPage(kReleasesPage);
            }
        }
        return 0;
    case WM_CLOSE:
        if (IsVideoBusy()) {
            ActivateVideoCapture();
            return 0;
        }
        break;
    case WM_DESTROY: {
        CancelCaptureTimer();
        hongxian::CloseDialog();
        CloseVideoCapture();
        CloseGifCapture();
        CloseScrollCapture();
        CloseCaptureOverlay();
        ClosePinWindows();
        ReleaseShortcuts();
        if (trayInstalled_) {
            NOTIFYICONDATAW item{};
            item.cbSize = sizeof(item);
            item.hWnd = window_;
            item.uID = kTrayIcon;
            Shell_NotifyIconW(NIM_DELETE, &item);
        }
        PostQuitMessage(restart_ ? kRestartExit : 0);
        return 0;
    }
    case WM_NCDESTROY:
        SetWindowLongPtrW(window_, GWLP_USERDATA, 0);
        break;
    }
    return DefWindowProcW(window_, message, wParam, lParam);
}

void Application::StartCapture(CaptureMode mode)
{
    CancelCaptureTimer();
    if (hongxian::RecordingActive()) {
        hongxian::ShowDialog(window_,CollaborationHost());
        return;
    }
    if (IsVideoCaptureOpen()) {
        ActivateVideoCapture();
        return;
    }
    if (IsGifCaptureOpen()) {
        ActivateGifCapture();
        return;
    }
    if (IsScrollCaptureOpen()) {
        ActivateScrollCapture();
        return;
    }
    if (!ShowCaptureOverlay(instance_, window_, PinFromCapture, mode, RememberCapture, showMagnifierInitially_,
                            toolbar_)) {
        ShowMessage(L"无法抓取桌面画面。");
    }
}

void Application::CancelCaptureTimer() {
    if (captureDue_) KillTimer(window_, kCaptureDelayTimer);
    captureDue_ = 0;
}

void Application::ScheduleCapture(unsigned seconds) {
    CancelCaptureTimer();
    if (IsScrollCaptureOpen() || IsGifCaptureOpen() || IsVideoCaptureOpen() ||
        IsCaptureOverlayOpen() || hongxian::RecordingActive()) return;
    if (SetTimer(window_, kCaptureDelayTimer, 150, nullptr)) {
        captureDue_ = GetTickCount64() + seconds * 1000ULL;
    } else {
        ShowMessage(L"无法启动延时截图。");
    }
}

void Application::RunCommand(UINT command)
{
    if (command >= kHistoryFirst && command < kHistoryFirst + capturedImages.size()) {
        try {
            if (ShowPinWindow(instance_, capturedImages[command - kHistoryFirst].image)) return;
        } catch (...) {
        }
        ShowMessage(L"无法打开这张截图的贴图窗口。");
        return;
    }
    if (command >= kPinGroupFirst && command < kPinGroupFirst + PinGroupCount()) {
        SelectPinGroup(command - kPinGroupFirst);
        return;
    }

    switch (command) {
    case Capture:
        StartCapture(CaptureMode::Annotate);
        break;
    case CaptureAndCopy:
        StartCapture(CaptureMode::AutoCopy);
        break;
    case CaptureFixedSize:
        StartCapture(CaptureMode::Custom);
        break;
    case CaptureText:
        StartCapture(CaptureMode::Ocr);
        break;
    case CapturePrevious:
        if (HasLastCaptureRegion()) StartCapture(CaptureMode::Repeat);
        else ShowMessage(L"先复制、保存或贴出一张截图，即可再次截取同一区域。", MB_ICONINFORMATION);
        break;
    case CaptureScrolling:
        StartCapture(CaptureMode::Scroll);
        break;
    case CaptureGif:
        StartCapture(CaptureMode::Gif);
        break;
    case CaptureVideo:
        StartCapture(CaptureMode::Video);
        break;
    case StopVideo:
        StopVideoCapture();
        break;
    case HongXian:
        CancelCaptureTimer();
        if (!hongxian::ShowDialog(window_,CollaborationHost())) ShowMessage(L"无法打开红线协作窗口。");
        break;
    case StopHongXian:
        hongxian::Revoke();
        break;
    case PickScreenColor:
        StartCapture(CaptureMode::PickColor);
        break;
    case CaptureInThreeSeconds:
    case CaptureInFiveSeconds:
        ScheduleCapture(command == CaptureInThreeSeconds ? 3 : 5);
        break;
    case CancelDelayedCapture:
        CancelCaptureTimer();
        break;
    case PinClipboard: {
        Image image = ReadClipboardImage(window_);
        if (image.Empty()) {
            if (!ShowClipboardColorPin(instance_, window_)) {
                ShowMessage(L"请先复制一张图片，或 #RGB、#RRGGBB 格式的色号。");
            }
        } else if (!ShowPinWindow(instance_, std::move(image))) {
            ShowMessage(L"无法打开贴图窗口。");
        }
        break;
    }
    case RestorePins:
        RestorePinWindowInput();
        break;
    case RestoreClosed:
        if (CanRestoreClosedPin() && !RestoreClosedPin(instance_)) ShowMessage(L"无法恢复刚关闭的贴图。");
        break;
    case ClosePins:
        CloseCurrentPinGroup();
        break;
    case TogglePins:
        TogglePinWindows();
        break;
    case CyclePins:
        CyclePinGroup();
        break;
    case NewPinGroup:
        if (!CreatePinGroup()) ShowMessage(L"无法新建贴图组。");
        break;
    case DeletePinGroup:
        DeleteEmptyCurrentPinGroup();
        break;
    case ClearHistory:
        capturedImages.clear();
        break;
    case ToggleShortcuts:
        shortcutsEnabled_ = !shortcutsEnabled_;
        if (shortcutsEnabled_) {
            RegisterShortcuts();
            NotifyHotkeyProblems();
        } else {
            ReleaseShortcuts();
        }
        break;
    case Preferences: {
        CancelCaptureTimer();
        editingPreferences_ = true;
        PreferencesEdit draft{*this, toolbar_};
        if (DialogBoxParamW(instance_, MAKEINTRESOURCEW(IDD_PREFERENCES), window_, PreferencesDialog,
                            reinterpret_cast<LPARAM>(&draft)) == -1) {
            ShowMessage(L"无法打开首选项。");
        }
        editingPreferences_ = false;
        break;
    }
    case Help:
        OpenPage(kHelpPage);
        break;
    case CheckUpdates:
        if (!checkingUpdates_) {
            checkingUpdates_ = StartUpdateCheck(window_, kUpdateMessage,
                GLIMPSHOT_VERSION_MAJOR, GLIMPSHOT_VERSION_MINOR, GLIMPSHOT_VERSION_PATCH);
            if (!checkingUpdates_) OpenPage(kReleasesPage);
        }
        break;
    case About:
        ShowMessage(L"掠影 Glimpshot v" GLIMPSHOT_VERSION_WIDE
                    L"\n\n浮光掠影\nWindows 原生截图、标注、贴图与录屏工具", MB_ICONINFORMATION);
        break;
    case Restart:
        if (IsGifSaveInProgress() || IsVideoBusy()) break;
        restart_ = true;
        DestroyWindow(window_);
        break;
    case Exit:
        if (!IsGifSaveInProgress() && !IsVideoBusy()) DestroyWindow(window_);
        break;
    }
}

void AppendSubmenu(HMENU parent, HMENU submenu, const wchar_t* label) {
    if (!AppendMenuW(parent, MF_POPUP, reinterpret_cast<UINT_PTR>(submenu), label)) DestroyMenu(submenu);
}

std::wstring Application::ShortcutLabel(Command command, const wchar_t* label) const {
    std::wstring text = label;
    if (shortcutsEnabled_) {
        for (std::size_t i = 0; i < kShortcuts.size(); ++i) {
            if (kShortcuts[i].command == command && hotkeys_[i].value) {
                text += L'\t';
                text += hotkeys_[i].id ? KeyName(hotkeys_[i].value) : L"快捷键未注册";
                break;
            }
        }
    }
    return text;
}

void Application::AppendHistoryMenu(HMENU menu) const {
    const HMENU history = CreatePopupMenu();
    if (!history) return;
    if (capturedImages.empty()) {
        AppendMenuW(history, MF_STRING | MF_GRAYED, 0,
                    historyEnabled ? L"暂无截图记录" : L"已关闭截图记录");
    } else {
        for (std::size_t i = 0; i < capturedImages.size(); ++i) {
            const auto& entry = capturedImages[i];
            wchar_t text[80]{};
            StringCchPrintfW(text, ARRAYSIZE(text), L"贴出 %02u:%02u:%02u  ·  %d × %d",
                             static_cast<unsigned>(entry.time.wHour),
                             static_cast<unsigned>(entry.time.wMinute),
                             static_cast<unsigned>(entry.time.wSecond), entry.image.width, entry.image.height);
            AppendMenuW(history, MF_STRING, kHistoryFirst + i, text);
        }
    }
    AppendSubmenu(menu, history, L"最近截图");
}

void Application::AppendPinMenu(HMENU menu) const {
    const HMENU groups = CreatePopupMenu();
    if (!groups) return;
    for (std::size_t i = 0; i < PinGroupCount(); ++i) {
        const auto label = L"贴图组 " + std::to_wstring(i + 1);
        const UINT flags = MF_STRING | (i == CurrentPinGroup() ? MF_CHECKED : MF_UNCHECKED);
        AppendMenuW(groups, flags, kPinGroupFirst + i, label.c_str());
    }
    AppendMenuW(groups, MF_SEPARATOR, 0, nullptr);
    const bool hasPins = HasPinsInCurrentGroup();
    AppendMenuW(groups, CanCreatePinGroup() ? MF_STRING : MF_GRAYED, NewPinGroup, L"新建贴图组");
    AppendMenuW(groups, !hasPins && PinGroupCount() > 1 ? MF_STRING : MF_GRAYED,
                DeletePinGroup, L"删除当前空组");
    AppendMenuW(groups, HasClickThroughPins() ? MF_STRING : MF_GRAYED, RestorePins, L"恢复贴图鼠标交互");
    AppendMenuW(groups, CanRestoreClosedPin() ? MF_STRING : MF_GRAYED, RestoreClosed, L"恢复刚关闭的贴图");
    AppendMenuW(groups, hasPins ? MF_STRING : MF_GRAYED, ClosePins, L"关闭本组贴图");
    AppendSubmenu(menu, groups, L"贴图管理");
}

void Application::ShowTrayMenu(POINT cursor)
{
    if (editingPreferences_ || trayMenuOpen_) return;
    const HMENU menu = CreatePopupMenu();
    if (!menu) return;
    const auto appendShortcut = [&](Command command, const wchar_t* label, bool enabled = true) {
        AppendMenuW(menu, enabled ? MF_STRING : MF_GRAYED, command, ShortcutLabel(command, label).c_str());
    };
    appendShortcut(Capture, L"开始截图");
    appendShortcut(CaptureAndCopy, L"截图后直接复制");
    appendShortcut(CaptureFixedSize, L"定尺寸截图…");
    appendShortcut(CapturePrevious, L"截取上次区域并复制", HasLastCaptureRegion());
    AppendMenuW(menu, MF_STRING, CaptureText, L"截图识别文字…");
    AppendMenuW(menu, MF_STRING, CaptureScrolling, L"滚动长截图…");
    AppendMenuW(menu, MF_STRING, CaptureGif, L"录制 GIF…");
    AppendMenuW(menu, MF_STRING, CaptureVideo, IsVideoCaptureOpen() ? L"显示录屏面板" : L"录制视频…");
    if (CanStopVideoCapture()) AppendMenuW(menu, MF_STRING, StopVideo, L"停止录屏并保存");
    AppendMenuW(menu, MF_STRING, PickScreenColor, L"屏幕取色…");
    if (const HMENU delayed = CreatePopupMenu()) {
        const UINT available = IsCaptureOverlayOpen() || IsScrollCaptureOpen() || IsGifCaptureOpen() ||
            IsVideoCaptureOpen() || hongxian::RecordingActive()
            ? MF_GRAYED : MF_STRING;
        AppendMenuW(delayed, available, CaptureInThreeSeconds, L"3 秒后截图");
        AppendMenuW(delayed, available, CaptureInFiveSeconds, L"5 秒后截图");
        if (captureDue_) AppendMenuW(delayed, MF_STRING, CancelDelayedCapture, L"取消倒计时");
        AppendSubmenu(menu, delayed, captureDue_ ? L"延时截图（倒计时中）" : L"延时截图");
    }
    AppendHistoryMenu(menu);
    AppendMenuW(menu, capturedImages.empty() ? MF_GRAYED : MF_STRING, ClearHistory, L"清空截图记录");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    appendShortcut(PinClipboard, L"贴出剪贴板图片或色卡");
    appendShortcut(TogglePins, ArePinWindowsVisible() ? L"隐藏全部贴图" : L"显示当前组贴图");
    appendShortcut(CyclePins, L"切换到下一贴图组", PinGroupCount() > 1);
    AppendPinMenu(menu);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, HongXian, hongxian::HasSession() ? L"红线 · 查看本次访问" : L"红线 · AI 协作…");
    if (hongxian::HasSession()) AppendMenuW(menu, MF_STRING, StopHongXian, L"停止所有 AI 访问");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (shortcutsEnabled_ ? MF_UNCHECKED : MF_CHECKED),
                ToggleShortcuts, L"禁用全局快捷键");
    AppendMenuW(menu, MF_STRING, Preferences, L"首选项…");
    AppendMenuW(menu, MF_STRING, Help, L"使用帮助");
    AppendMenuW(menu, checkingUpdates_ ? MF_GRAYED : MF_STRING, CheckUpdates,
                checkingUpdates_ ? L"正在检查更新…" : L"检查更新…");
    AppendMenuW(menu, MF_STRING, About, L"关于掠影");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    const UINT exitState = IsGifSaveInProgress() || IsVideoBusy() ? MF_GRAYED : MF_STRING;
    AppendMenuW(menu, exitState, Restart, L"重新启动掠影");
    AppendMenuW(menu, exitState, Exit, L"退出掠影");
    SetMenuDefaultItem(menu, Capture, FALSE);

    SetForegroundWindow(window_);
    trayMenuOpen_ = true;
    const UINT selected = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
                                         cursor.x, cursor.y, 0, window_, nullptr);
    trayMenuOpen_ = false;
    DestroyMenu(menu);
    PostMessageW(window_, WM_NULL, 0, 0);
    if (selected) {
        PostMessageW(window_, WM_COMMAND, selected, 0);
    } else {
        NOTIFYICONDATAW item{};
        item.cbSize = sizeof(item);
        item.hWnd = window_;
        item.uID = kTrayIcon;
        Shell_NotifyIconW(NIM_SETFOCUS, &item);
    }
}

void Application::ShowMessage(const wchar_t* message, UINT icon) const
{
    MessageBoxW(window_, message, kName, MB_OK | icon);
}

void Application::OpenPage(const wchar_t* url) const {
    if (reinterpret_cast<INT_PTR>(ShellExecuteW(window_, L"open", url, nullptr, nullptr, SW_SHOWNORMAL)) <= 32) {
        ShowMessage(L"无法打开浏览器。");
    }
}

bool Application::InstallTrayIcon()
{
    NOTIFYICONDATAW item{};
    item.cbSize = sizeof(item);
    item.hWnd = window_;
    item.uID = kTrayIcon;
    item.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    item.uCallbackMessage = kTrayMessage;
    item.hIcon = icon_;
    StringCchCopyW(item.szTip, ARRAYSIZE(item.szTip), kName);
    trayInstalled_ = Shell_NotifyIconW(NIM_ADD, &item) != FALSE;
    item.uVersion = NOTIFYICON_VERSION_4;
    modernTray_ = trayInstalled_ && Shell_NotifyIconW(NIM_SETVERSION, &item);
    return trayInstalled_;
}

void Application::NotifyHotkeyProblems() const
{
    if (std::none_of(hotkeys_.begin(), hotkeys_.end(), [](const Hotkey& key) {
        return key.value && !key.id;
    })) return;
    NOTIFYICONDATAW item{};
    item.cbSize = sizeof(item);
    item.hWnd = window_;
    item.uID = kTrayIcon;
    item.uFlags = NIF_INFO;
    item.dwInfoFlags = NIIF_INFO;
    StringCchCopyW(item.szInfoTitle, ARRAYSIZE(item.szInfoTitle), L"部分全局快捷键无法注册");
    StringCchCopyW(item.szInfo, ARRAYSIZE(item.szInfo),
                   L"可能已被其他程序占用。你可以从托盘使用掠影或更改快捷键。");
    Shell_NotifyIconW(NIM_MODIFY, &item);
}

void Application::LoadPreferences()
{
    ShortcutValues values{};
    for (std::size_t i = 0; i < values.size(); ++i) values[i] = kShortcuts[i].defaultKey;
    if (!settingsDirectory_.empty()) {
        const auto path = settingsDirectory_ + L"\\settings.ini";
        wchar_t saved[96]{};
        showMagnifierInitially_ = GetPrivateProfileIntW(L"Preferences", L"Magnifier", 0, path.c_str()) != 0;
        historyEnabled = GetPrivateProfileIntW(L"Preferences", L"History", 1, path.c_str()) != 0;
        wchar_t toolbar[256]{};
        const DWORD toolbarLength = GetPrivateProfileStringW(L"Preferences", L"Toolbar", L"", toolbar,
                                                              ARRAYSIZE(toolbar), path.c_str());
        toolbar_ = toolbarLength < ARRAYSIZE(toolbar) - 1
            ? ReadToolbarLayout({toolbar, toolbarLength}) : kDefaultToolbarLayout;
        if (!GetPrivateProfileStringW(L"Preferences", L"Bindings", L"", saved, ARRAYSIZE(saved), path.c_str())) {
            GetPrivateProfileStringW(L"Shortcuts", L"Bindings", L"", saved, ARRAYSIZE(saved), path.c_str());
        }
        ShortcutValues stored{};
        if (ReadShortcutValues(saved, stored)) {
            values = stored;
        } else {
            const UINT packed = GetPrivateProfileIntW(
                L"Shortcuts", L"Keys", PackedKeys(VK_F1, VK_F3), path.c_str());
            const WORD capture = NormalizeKey(LOWORD(packed));
            const WORD pin = NormalizeKey(HIWORD(packed));
            if (ValidKey(capture) && ValidKey(pin) && capture != pin) {
                values[0] = capture;
                values[1] = pin;
                // Older custom keys take precedence over newly introduced defaults.
                for (std::size_t i = 2; i < values.size(); ++i) {
                    if (values[i] == capture || values[i] == pin) values[i] = 0;
                }
            }
        }
    }
    for (std::size_t i = 0; i < values.size(); ++i) hotkeys_[i].value = values[i];
    RegisterShortcuts();
}

void Application::RegisterShortcuts()
{
    for (std::size_t i = 0; i < hotkeys_.size(); ++i) {
        auto& hotkey = hotkeys_[i];
        const int id = kFirstHotkey + static_cast<int>(i);
        if (hotkey.value && RegisterHotKey(window_, id, Modifiers(hotkey.value), LOBYTE(hotkey.value))) {
            hotkey.id = id;
        }
    }
}

const wchar_t* Application::SavePreferences(const ShortcutValues& values, bool magnifier, bool history,
                                             const ToolbarLayout& toolbar)
{
    if (!ValidShortcuts(values)) {
        return L"请为各操作使用不同的组合键。可留空，或使用功能键、带 Ctrl、Alt、Shift 的组合键。F12 由系统保留。";
    }
    const auto path = settingsDirectory_ + L"\\settings.ini";
    std::wstring section = L"Bindings=";
    for (const WORD key : values) {
        section += std::to_wstring(key);
        section += L',';
    }
    // Write the general options and bindings as one INI section after registering the keys.
    section.back() = L'\0';
    section += magnifier ? L"Magnifier=1" : L"Magnifier=0";
    section += L'\0';
    section += history ? L"History=1" : L"History=0";
    section += L'\0';
    section += L"Toolbar=";
    section += SerializeToolbarLayout(toolbar);
    section += L'\0';

    std::array<Hotkey, kShortcuts.size()> next{};
    std::array<int, kShortcuts.size()> added{};
    const auto hasId = [](const auto& bindings, int id) {
        return std::any_of(bindings.begin(), bindings.end(), [id](const Hotkey& key) { return key.id == id; });
    };
    const auto rollback = [&] {
        for (const int id : added) {
            if (id) UnregisterHotKey(window_, id);
        }
    };
    for (std::size_t i = 0; i < next.size(); ++i) {
        auto& key = next[i];
        key.value = values[i];
        if (!key.value || !shortcutsEnabled_) continue;
        const auto previous = std::find_if(hotkeys_.begin(), hotkeys_.end(), [&](const Hotkey& old) {
            return old.id && old.value == key.value;
        });
        if (previous != hotkeys_.end()) {
            key.id = previous->id;
            continue;
        }
        int id = kFirstHotkey;
        while (hasId(hotkeys_, id) || hasId(next, id)) ++id;
        if (!RegisterHotKey(window_, id, Modifiers(key.value), LOBYTE(key.value))) {
            // A previously unavailable binding can stay unavailable while other preferences change.
            if (!hotkeys_[i].id && hotkeys_[i].value == key.value) continue;
            rollback();
            return L"该快捷键无法注册。请选择其他组合键。";
        }
        key.id = id;
        added[i] = id;
    }
    if (settingsDirectory_.empty() ||
        (!CreateDirectoryW(settingsDirectory_.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) ||
        !WritePrivateProfileSectionW(L"Preferences", section.c_str(), path.c_str())) {
        rollback();
        return L"无法保存首选项。";
    }
    for (const auto& key : hotkeys_) {
        if (key.id && !hasId(next, key.id)) UnregisterHotKey(window_, key.id);
    }
    hotkeys_ = next;
    toolbar_ = toolbar;
    showMagnifierInitially_ = magnifier;
    historyEnabled = history;
    if (!historyEnabled) capturedImages.clear();
    return nullptr;
}

void Application::ReleaseShortcuts()
{
    for (auto& key : hotkeys_) {
        if (key.id) UnregisterHotKey(window_, std::exchange(key.id, 0));
    }
}

INT_PTR CALLBACK Application::PreferencesDialog(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam)
{
    if (message == WM_INITDIALOG) {
        const auto& app = reinterpret_cast<const PreferencesEdit*>(lParam)->app;
        SetWindowLongPtrW(dialog, DWLP_USER, lParam);
        CheckDlgButton(dialog, IDC_DEFAULT_MAGNIFIER, app.showMagnifierInitially_ ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(dialog, IDC_KEEP_HISTORY, historyEnabled ? BST_CHECKED : BST_UNCHECKED);
        for (std::size_t i = 0; i < kShortcuts.size(); ++i) {
            const HWND field = GetDlgItem(dialog, kShortcuts[i].control);
            SendMessageW(field, HKM_SETHOTKEY, app.hotkeys_[i].value, 0);
            SetWindowSubclass(field, ShortcutFieldProc, 1, 0);
        }
        return TRUE;
    }
    if (message != WM_COMMAND) return FALSE;
    auto* draft = reinterpret_cast<PreferencesEdit*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (!draft) return FALSE;
    switch (LOWORD(wParam)) {
    case IDC_EDIT_TOOLBAR:
        if (EditToolbarLayout(dialog, draft->toolbar) == -1) {
            MessageBoxW(dialog, L"无法打开工具栏设置。", kName, MB_OK | MB_ICONWARNING);
        }
        return TRUE;
    case IDC_RESET_SHORTCUTS:
        for (const auto& key : kShortcuts) {
            SendDlgItemMessageW(dialog, key.control, HKM_SETHOTKEY, key.defaultKey, 0);
        }
        return TRUE;
    case IDOK: {
        ShortcutValues values{};
        for (std::size_t i = 0; i < kShortcuts.size(); ++i) {
            values[i] = NormalizeKey(static_cast<WORD>(
                SendDlgItemMessageW(dialog, kShortcuts[i].control, HKM_GETHOTKEY, 0, 0)));
        }
        const bool magnifier = IsDlgButtonChecked(dialog, IDC_DEFAULT_MAGNIFIER) == BST_CHECKED;
        const bool history = IsDlgButtonChecked(dialog, IDC_KEEP_HISTORY) == BST_CHECKED;
        if (const wchar_t* error = draft->app.SavePreferences(values, magnifier, history, draft->toolbar)) {
            MessageBoxW(dialog, error, kName, MB_OK | MB_ICONWARNING);
        } else {
            EndDialog(dialog, IDOK);
        }
        return TRUE;
    }
    case IDCANCEL:
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    return FALSE;
}

} // namespace
} // namespace glimpshot

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int)
{
    const HANDLE singleton = CreateMutexExW(nullptr, L"Local\\Glimpshot.SingleInstance", 0, SYNCHRONIZE);
    if (!singleton) {
        MessageBoxW(nullptr, L"无法建立掠影的单实例锁。", L"掠影 Glimpshot", MB_OK | MB_ICONERROR);
        return 1;
    }
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(singleton);
        MessageBoxW(nullptr, L"掠影已经在系统托盘运行。", L"掠影 Glimpshot", MB_OK | MB_ICONINFORMATION);
        return 0;
    }

    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (FAILED(com)) {
        CloseHandle(singleton);
        MessageBoxW(nullptr, L"无法初始化 Windows 图像组件。", L"掠影 Glimpshot", MB_OK | MB_ICONERROR);
        return 1;
    }
    glimpshot::Application app(instance);
    const int result = app.Run();
    CoUninitialize();
    CloseHandle(singleton);
    if (result == glimpshot::kRestartExit) {
        std::array<wchar_t, 32768> executable{};
        const DWORD length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process{};
        if (!length || length >= executable.size() ||
            !CreateProcessW(executable.data(), nullptr, nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                            &startup, &process)) {
            MessageBoxW(nullptr, L"无法重新启动掠影。", L"掠影 Glimpshot", MB_OK | MB_ICONWARNING);
            return 1;
        }
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        return 0;
    }
    return result;
}
