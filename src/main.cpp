#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <strsafe.h>
#include <windowsx.h>

#include <algorithm>
#include <array>
#include <string>
#include <utility>

#include "capture_overlay.h"
#include "image.h"
#include "pin_window.h"
#include "resources.h"

namespace glimpshot {
namespace {

constexpr wchar_t kName[] = L"掠影 Glimpshot";
constexpr wchar_t kWindowClass[] = L"Glimpshot.Controller";
constexpr UINT kTrayMessage = WM_APP + 1;
constexpr UINT kTrayIcon = 1;
constexpr int kFirstHotkey = 100;
constexpr WORD kShortcutFlags = HOTKEYF_SHIFT | HOTKEYF_CONTROL | HOTKEYF_ALT;

enum Command : UINT {
    Capture = 200,
    PinClipboard,
    RestorePins,
    ClosePins,
    ShortcutSettings,
    Exit,
};

struct Hotkey {
    WORD value{};
    int id{};
};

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

class Application {
public:
    explicit Application(HINSTANCE instance) : instance_(instance) {}
    int Run();

private:
    static LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
    static INT_PTR CALLBACK ShortcutDialog(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam);

    LRESULT OnMessage(UINT message, WPARAM wParam, LPARAM lParam);
    void RunCommand(UINT command);
    void ShowTrayMenu(POINT cursor);
    void ShowMessage(const wchar_t* message, UINT icon = MB_ICONWARNING) const;
    bool InstallTrayIcon();
    void NotifyHotkeyProblems() const;
    void LoadShortcuts();
    const wchar_t* UpdateShortcuts(WORD capture, WORD pin);
    void ReleaseShortcuts();

    HINSTANCE instance_{};
    HWND window_{};
    UINT taskbarCreated_{};
    HICON icon_{};
    bool modernTray_{};
    bool trayInstalled_{};
    bool editingShortcuts_{};
    std::array<Hotkey, 2> hotkeys_{{{VK_F1, 0}, {VK_F3, 0}}};
    std::wstring settingsDirectory_;
};

int Application::Run()
{
    const INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_HOTKEY_CLASS};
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
    LoadShortcuts();
    NotifyHotkeyProblems();

    MSG message{};
    BOOL result{};
    while ((result = GetMessageW(&message, nullptr, 0, 0)) > 0) {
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
        } else if (!editingShortcuts_ &&
                   (notification == selectEvent || notification == NIN_KEYSELECT)) {
            PostMessageW(window_, WM_COMMAND, Capture, 0);
        }
        return 0;
    }
    case WM_HOTKEY: {
        for (std::size_t i = 0; i < hotkeys_.size(); ++i) {
            const auto& hotkey = hotkeys_[i];
            if (!hotkey.id || wParam != static_cast<WPARAM>(hotkey.id)) continue;
            if (!editingShortcuts_) {
                RunCommand(i == 0 ? Capture : PinClipboard);
            } else if (HWND field = GetFocus()) {
                const int control = GetDlgCtrlID(field);
                if (control == IDC_SCREENSHOT_HOTKEY || control == IDC_PIN_HOTKEY) {
                    SendMessageW(field, HKM_SETHOTKEY, hotkey.value, 0);
                }
            }
            break;
        }
        return 0;
    }
    case WM_COMMAND:
        if (!editingShortcuts_) RunCommand(LOWORD(wParam));
        return 0;
    case WM_DESTROY: {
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
        PostQuitMessage(0);
        return 0;
    }
    case WM_NCDESTROY:
        SetWindowLongPtrW(window_, GWLP_USERDATA, 0);
        break;
    }
    return DefWindowProcW(window_, message, wParam, lParam);
}

void Application::RunCommand(UINT command)
{
    switch (command) {
    case Capture:
        if (!ShowCaptureOverlay(instance_, window_, PinFromCapture)) {
            ShowMessage(L"无法抓取桌面画面。");
        }
        break;
    case PinClipboard: {
        Image image = ReadClipboardImage(window_);
        if (image.Empty()) {
            ShowMessage(L"剪贴板暂时没有可读取的图片。");
        } else if (!ShowPinWindow(instance_, std::move(image))) {
            ShowMessage(L"无法打开贴图窗口。");
        }
        break;
    }
    case RestorePins:
        RestorePinWindowInput();
        break;
    case ClosePins:
        ClosePinWindows();
        break;
    case ShortcutSettings:
        editingShortcuts_ = true;
        if (DialogBoxParamW(instance_, MAKEINTRESOURCEW(IDD_SHORTCUTS), window_, ShortcutDialog,
                            reinterpret_cast<LPARAM>(this)) == -1) {
            ShowMessage(L"无法打开快捷键设置。");
        }
        editingShortcuts_ = false;
        break;
    case Exit:
        DestroyWindow(window_);
        break;
    }
}

void Application::ShowTrayMenu(POINT cursor)
{
    if (editingShortcuts_) return;
    const HMENU menu = CreatePopupMenu();
    if (!menu) return;
    const auto captureLabel = L"截图\t" + (hotkeys_[0].id ? KeyName(hotkeys_[0].value) : L"快捷键未注册");
    const auto pinLabel = L"贴出剪贴板图片\t" + (hotkeys_[1].id ? KeyName(hotkeys_[1].value) : L"快捷键未注册");
    AppendMenuW(menu, MF_STRING, Capture, captureLabel.c_str());
    AppendMenuW(menu, MF_STRING, PinClipboard, pinLabel.c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, RestorePins, L"恢复所有贴图交互");
    AppendMenuW(menu, MF_STRING, ClosePins, L"关闭所有贴图");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ShortcutSettings, L"快捷键设置…");
    AppendMenuW(menu, MF_STRING, Exit, L"退出掠影");
    SetMenuDefaultItem(menu, Capture, FALSE);

    SetForegroundWindow(window_);
    const UINT selected = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
                                         cursor.x, cursor.y, 0, window_, nullptr);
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
    if (hotkeys_[0].id && hotkeys_[1].id) return;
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

void Application::LoadShortcuts()
{
    if (!settingsDirectory_.empty()) {
        const auto path = settingsDirectory_ + L"\\settings.ini";
        const UINT packed = GetPrivateProfileIntW(
            L"Shortcuts", L"Keys", PackedKeys(VK_F1, VK_F3), path.c_str());
        const WORD capture = NormalizeKey(LOWORD(packed));
        const WORD pin = NormalizeKey(HIWORD(packed));
        if (ValidKey(capture) && ValidKey(pin) && capture != pin) {
            hotkeys_[0].value = capture;
            hotkeys_[1].value = pin;
        }
    }
    for (std::size_t i = 0; i < hotkeys_.size(); ++i) {
        auto& hotkey = hotkeys_[i];
        const int id = kFirstHotkey + static_cast<int>(i);
        if (RegisterHotKey(window_, id, Modifiers(hotkey.value), LOBYTE(hotkey.value))) {
            hotkey.id = id;
        }
    }
}

const wchar_t* Application::UpdateShortcuts(WORD capture, WORD pin)
{
    if (!ValidKey(capture) || !ValidKey(pin)) {
        return L"请选择功能键，或包含 Ctrl、Alt、Shift 的组合键。F12 由系统保留。";
    }
    if (capture == pin) return L"截图和贴图需要不同的快捷键。";
    const auto path = settingsDirectory_ + L"\\settings.ini";
    const auto packed = std::to_wstring(PackedKeys(capture, pin));

    std::array<Hotkey, 2> next{{{capture, 0}, {pin, 0}}};
    std::array<int, 2> added{};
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
            rollback();
            return L"该快捷键无法注册。请选择其他组合键。";
        }
        key.id = id;
        added[i] = id;
    }
    if (settingsDirectory_.empty() ||
        (!CreateDirectoryW(settingsDirectory_.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) ||
        !WritePrivateProfileStringW(L"Shortcuts", L"Keys", packed.c_str(), path.c_str())) {
        rollback();
        return L"无法保存快捷键设置。";
    }
    for (const auto& key : hotkeys_) {
        if (key.id && !hasId(next, key.id)) UnregisterHotKey(window_, key.id);
    }
    hotkeys_ = next;
    return nullptr;
}

void Application::ReleaseShortcuts()
{
    for (auto& key : hotkeys_) {
        if (key.id) UnregisterHotKey(window_, std::exchange(key.id, 0));
    }
}

INT_PTR CALLBACK Application::ShortcutDialog(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam)
{
    if (message == WM_INITDIALOG) {
        auto* app = reinterpret_cast<Application*>(lParam);
        SetWindowLongPtrW(dialog, DWLP_USER, reinterpret_cast<LONG_PTR>(app));
        SendDlgItemMessageW(dialog, IDC_SCREENSHOT_HOTKEY, HKM_SETHOTKEY, app->hotkeys_[0].value, 0);
        SendDlgItemMessageW(dialog, IDC_PIN_HOTKEY, HKM_SETHOTKEY, app->hotkeys_[1].value, 0);
        return TRUE;
    }
    if (message != WM_COMMAND) return FALSE;
    switch (LOWORD(wParam)) {
    case IDOK: {
        auto* app = reinterpret_cast<Application*>(GetWindowLongPtrW(dialog, DWLP_USER));
        const auto value = [&](int control) {
            return NormalizeKey(static_cast<WORD>(SendDlgItemMessageW(dialog, control, HKM_GETHOTKEY, 0, 0)));
        };
        if (const wchar_t* error = app->UpdateShortcuts(value(IDC_SCREENSHOT_HOTKEY), value(IDC_PIN_HOTKEY))) {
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
    return result;
}
