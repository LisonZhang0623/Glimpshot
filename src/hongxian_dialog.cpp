#include "hongxian_dialog.h"

#include "capture_overlay.h"
#include "gif_capture.h"
#include "hongxian_channel.h"
#include "recording_panel.h"
#include "resources.h"
#include "scroll_capture.h"
#include "video_capture.h"

#include <dwmapi.h>
#include <wtsapi32.h>

#include <algorithm>
#include <array>
#include <cwchar>

namespace glimpshot::hongxian {
namespace {

constexpr UINT_PTR timer = 1;
constexpr std::array durations{5,15,30,60};
constexpr unsigned screenActions = Capture | Window | Ocr | Color | Gif | Video;
constexpr unsigned imageSources = Capture | Window | History;
struct Choice { int control; unsigned bit; const wchar_t* label; };
constexpr Choice choices[] = {
    {IDC_HX_CAPTURE,Capture,L"区域截图"}, {IDC_HX_WINDOW,Window,L"窗口截图"},
    {IDC_HX_OCR,Ocr,L"OCR"}, {IDC_HX_COLOR,Color,L"取色"},
    {IDC_HX_PIN,Pin,L"贴图"}, {IDC_HX_HISTORY,History,L"历史"},
    {IDC_HX_ANNOTATE,Annotate,L"标注"}, {IDC_HX_GIF,Gif,L"GIF"},
    {IDC_HX_VIDEO,Video,L"MP4"}, {IDC_HX_SYSTEM,SystemAudio,L"系统声音"},
    {IDC_HX_MIC,Microphone,L"麦克风"}, {IDC_HX_POINTER,Pointer,L"虚拟鼠标"}
};

struct Panel {
    HWND window{}, owner{};
    RECT area{};
    Host host;
    std::unique_ptr<Channel> channel;
    bool choosing{}, closing{}, registered{};
    int pointer{};
};
std::shared_ptr<Panel> active;

bool Capturing() {
    return IsCaptureOverlayOpen() || IsScrollCaptureOpen() || IsGifCaptureOpen() || IsVideoCaptureOpen();
}

void Label(HWND window,int control,const std::wstring& value) {
    wchar_t previous[256]{};
    GetDlgItemTextW(window,control,previous,static_cast<int>(std::size(previous)));
    if (previous != value) SetDlgItemTextW(window,control,value.c_str());
}

std::wstring AreaLabel(const RECT& area) {
    if (IsRectEmpty(&area)) return L"尚未选择屏幕区域";
    wchar_t text[120]{};
    std::swprintf(text,std::size(text),L"(%ld, %ld)   ·   %ld × %ld 像素",area.left,area.top,
                  area.right-area.left,area.bottom-area.top);
    return text;
}

unsigned Options(HWND window) {
    unsigned mask = 0;
    for (const auto& item : choices) {
        if (IsDlgButtonChecked(window,item.control) == BST_CHECKED) mask |= item.bit;
    }
    return mask;
}

void UpdateChoices(Panel& panel) {
    const HWND window = panel.window;
    const auto options = Options(window);
    auto dependent = [&](int id, bool enabled) {
        if (!enabled) CheckDlgButton(window,id,BST_UNCHECKED);
        EnableWindow(GetDlgItem(window,id),enabled);
    };
    dependent(IDC_HX_SYSTEM,options & Video);
    dependent(IDC_HX_MIC,options & Video);
    dependent(IDC_HX_POINTER,options & (Video | Gif));
    dependent(IDC_HX_PIN,options & imageSources);
    dependent(IDC_HX_ANNOTATE,options & imageSources);
    const auto flags = Options(window);
    const bool needArea = (flags & screenActions) && IsRectEmpty(&panel.area);
    Label(window,IDC_HX_AREA,AreaLabel(panel.area));
    const wchar_t* hint = !flags ? L"请勾选允许的操作。贴图和标注需要截图或历史权限。" :
        needArea ? L"请选择允许访问的屏幕区域。按 Esc 可取消框选。" :
        (flags & Video) && !VideoOutputSize(panel.area).cx ? L"录制 MP4 需要更大的选区，请重新框选。" : L"本次授权不会在重启后保留。";
    Label(window,IDC_HX_HINT,hint);
    EnableWindow(GetDlgItem(window,IDC_HX_ENABLE), flags && !needArea &&
                 (!(flags & Video) || VideoOutputSize(panel.area).cx));
}

void Chosen(RECT area) {
    const auto panel = active;
    if (!panel || panel->closing || !panel->choosing) return;
    panel->choosing = false;
    if (!IsRectEmpty(&area)) panel->area = area;
    UpdateChoices(*panel);
    ShowWindow(panel->window,SW_SHOW);
    SetForegroundWindow(panel->window);
}

void Choose(Panel& panel) {
    if (Capturing()) {
        Label(panel.window,IDC_HX_HINT,L"请先结束正在进行的截图或录制。");
        return;
    }
    panel.choosing = true;
    ShowWindow(panel.window,SW_HIDE);
    DwmFlush();
    if (!ShowCaptureOverlay(GetModuleHandleW(nullptr),panel.owner,nullptr,CaptureMode::GrantArea,
                            nullptr,false,kDefaultToolbarLayout,Chosen)) {
        Chosen({});
        Label(panel.window,IDC_HX_HINT,L"无法打开屏幕选区，请稍后重试。");
    }
}

void CopyConfig(HWND window) {
    auto path = HelperPath();
    if (path.empty() || GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        Label(window,IDC_HX_HINT,L"请把 Glimpshot-MCP.exe 放在主程序旁边。");
        return;
    }
    std::replace(path.begin(),path.end(),L'\\',L'/');
    const auto config = L"{\r\n  \"mcpServers\": {\r\n    \"glimpshot\": {\r\n      \"command\": \"" +
        path + L"\",\r\n      \"args\": []\r\n    }\r\n  }\r\n}";
    Label(window,IDC_HX_HINT,CopyTextToClipboard(window,config) ?
          L"已复制 JSON 配置。添加到 MCP 客户端后再开启本次访问。" : L"剪贴板正忙，请稍后再试。");
}

void Position(Panel& panel, bool compact) {
    const auto window = panel.window;
    for (auto control = GetWindow(window,GW_CHILD); control; control = GetWindow(control,GW_HWNDNEXT)) {
        const int id = GetDlgCtrlID(control);
        const bool live = id >= IDC_HX_STATUS && id <= IDC_HX_CURSOR;
        ShowWindow(control, (live == compact) && id != IDC_HX_CURSOR ? SW_SHOWNA : SW_HIDE);
    }
    RECT work = RecordingWorkArea(panel.area);
    if (IsRectEmpty(&work)) return;
    // Recalculate dialog units after a possible per-monitor DPI change.
    SetWindowPos(window,compact ? HWND_TOPMOST : HWND_NOTOPMOST,work.left,work.top,0,0,SWP_NOSIZE | SWP_NOACTIVATE);
    RECT client{0,0,308,compact ? 119L : 280L};
    MapDialogRect(window,&client);
    AdjustWindowRectExForDpi(&client,static_cast<DWORD>(GetWindowLongPtrW(window,GWL_STYLE)),FALSE,
                             static_cast<DWORD>(GetWindowLongPtrW(window,GWL_EXSTYLE)),GetDpiForWindow(window));
    const auto width = client.right-client.left, height = client.bottom-client.top;
    const auto pos = compact ? RecordingPanelPosition(panel.area,work,width,height) :
        POINT{work.left + (work.right-work.left-width)/2,work.top + (work.bottom-work.top-height)/2};
    SetWindowPos(window,compact ? HWND_TOPMOST : HWND_NOTOPMOST,pos.x,pos.y,width,height,SWP_NOACTIVATE);
    SetWindowDisplayAffinity(window,compact ? WDA_EXCLUDEFROMCAPTURE : WDA_NONE);
    SetFocus(GetDlgItem(window,compact ? IDC_HX_REVOKE : IDC_HX_SELECT));
}

void Enable(Panel& panel) {
    if (panel.channel || panel.choosing) return;
    const HWND window = panel.window;
    UpdateChoices(panel);
    if (!IsWindowEnabled(GetDlgItem(window,IDC_HX_ENABLE))) return;
    if (!panel.registered) {
        panel.registered = WTSRegisterSessionNotification(window,NOTIFY_FOR_THIS_SESSION) != FALSE;
        if (!panel.registered) {
            Label(window,IDC_HX_HINT,L"无法监听 Windows 锁屏通知，暂不能开启访问，请稍后重试。");
            return;
        }
    }
    if (Capturing()) {
        Label(window,IDC_HX_HINT,L"请先结束当前截图或录制。");
        return;
    }
    const auto index = static_cast<unsigned>(SendDlgItemMessageW(window,IDC_HX_MINUTES,CB_GETCURSEL,0,0));
    if (index >= durations.size()) return;
    const auto duration = durations[index] * 60000;
    const auto flags = Options(window);
    Grant grant{(flags & screenActions) ? panel.area : RECT{},flags,NowMs()+duration,GetTickCount64()+duration};
    auto channel = std::make_unique<Channel>(grant,panel.host);
    if (!SetTimer(window,timer,80,nullptr)) {
        Label(window,IDC_HX_HINT,L"无法启动访问计时器。");
        return;
    }
    panel.channel = std::move(channel);
    std::wstring rights;
    for (const auto& choice : choices) {
        if (grant.permissions & choice.bit) {
            if (!rights.empty()) rights += L" · ";
            rights += choice.label;
        }
    }
    Label(window,IDC_HX_RIGHTS,rights);
    Label(window,IDC_HX_STATUS,L"正在建立本机连接…");
    Label(window,IDC_HX_ACTIVITY,L"等待客户端");
    Label(window,IDC_HX_RECORDING,L"当前没有 AI 录制");
    panel.pointer = 0;
    Position(panel,true);
    EnableWindow(GetDlgItem(window,IDC_HX_REVOKE),TRUE);
    EnableWindow(GetDlgItem(window,IDC_HX_STOP),FALSE);
    EnableWindow(GetDlgItem(window,IDC_HX_PAUSE),FALSE);
}

void DrawCursor(const DRAWITEMSTRUCT& item) {
    const auto dc = item.hDC;
    const auto w = item.rcItem.right, h = item.rcItem.bottom;
    FillRect(dc,&item.rcItem,GetSysColorBrush(COLOR_BTNFACE));
    const auto old = SelectObject(dc,GetStockObject(DC_BRUSH));
    const auto pen = SelectObject(dc,GetStockObject(NULL_PEN));
    SetDCBrushColor(dc,RGB(190,49,54));
    const POINT points[]{{w/8,h/5},{w*9/10,h/2},{w*5/8,h*3/5},{w*3/5,h*9/10}};
    Polygon(dc,points,static_cast<int>(std::size(points)));
    SelectObject(dc,pen);
    SelectObject(dc,old);
}

void SetPointer(Panel& panel, int target) {
    if (panel.pointer == target) return;
    panel.pointer = target;
    const auto pointer = GetDlgItem(panel.window,IDC_HX_CURSOR);
    if (!target) {
        ShowWindow(pointer,SW_HIDE);
        return;
    }
    const LONG x = target == 1 ? 5 : 90;
    RECT rect{x,92,x+15,110};
    MapDialogRect(panel.window,&rect);
    SetWindowPos(pointer,HWND_TOP,rect.left,rect.top,rect.right-rect.left,rect.bottom-rect.top,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

void TickPanel(Panel& panel) {
    if (!panel.channel) return;
    const auto window = panel.window;
    auto& live = panel.channel->live;
    if (live.finished) {
        KillTimer(window,timer);
        const auto error = live.revoked ? L"访问已停止。" :
            NowMs() >= live.grant.expires || GetTickCount64() >= live.grant.deadline ? L"本次访问已到期。" :
            live.error.empty() ? L"未能连接或连接中断，请检查辅助程序和本机权限。" : live.error;
        panel.channel.reset();
        if (panel.closing) {
            DestroyWindow(window);
            return;
        }
        Position(panel,false);
        UpdateChoices(panel);
        Label(window,IDC_HX_HINT,error);
        return;
    }
    if (!live.Active()) {
        Label(window,IDC_HX_STATUS,L"访问已停止，正在清理临时文件…");
        EnableWindow(GetDlgItem(window,IDC_HX_REVOKE),FALSE);
        return;
    }
    live.busy = Capturing();
    live.Pump();
    if (!live.connected || !panel.window) return;
    const auto seconds = (live.grant.deadline - std::min(live.grant.deadline,GetTickCount64()) + 999)/1000;
    wchar_t status[140]{};
    const auto area = IsRectEmpty(&live.grant.area) ? std::wstring(L"仅历史图片") : AreaLabel(live.grant.area);
    std::swprintf(status,std::size(status),L"已授权   %02llu:%02llu   ·   %ls",seconds/60,seconds%60,area.c_str());
    Label(window,IDC_HX_STATUS,status);
    const auto state = live.Snapshot();
    if (!state.action.empty()) {
        const std::wstring client = state.client.empty() ? L"MCP" : state.client;
        Label(window,IDC_HX_ACTIVITY,L"最近操作  ·  " + state.action + L"     客户端自报  ·  " + client);
    }
    SetPointer(panel,state.pointerUntil > GetTickCount64() ? state.pointerTarget : 0);
    const auto& job = state.recording;
    if (!job) return;
    const auto phase = job->phase.load();
    const bool paused = phase == RecordingPhase::Paused;
    const bool running = !job->stop && (paused || phase == RecordingPhase::Recording);
    const bool busy = !job->stop && phase < RecordingPhase::Finishing;
    EnableWindow(GetDlgItem(window,IDC_HX_STOP),busy);
    EnableWindow(GetDlgItem(window,IDC_HX_PAUSE),running && !state.gif && job->pause == paused);
    Label(window,IDC_HX_PAUSE,paused ? L"继续" : L"暂停");
    const auto elapsed = job->elapsed.load()/kMediaSecond;
    const auto* action = phase == RecordingPhase::Done ? (job->saved ? L"已完成" : L"未保存") :
        !busy ? L"正结束" : phase == RecordingPhase::Starting ? L"准备中" : paused ? L"已暂停" : L"录制中";
    std::swprintf(status,std::size(status),L"%ls %ls   %02lld:%02lld%ls%ls",state.gif ? L"GIF" : L"MP4",
        action,elapsed/60,elapsed%60,job->systemAudio ? L"  ·  系统声音" : L"",job->microphone ? L"  ·  麦克风" : L"");
    Label(window,IDC_HX_RECORDING,status);
}

INT_PTR CALLBACK DialogProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    const auto panel = active;
    if (!panel) return FALSE;
    if (message == WM_INITDIALOG) {
        if (panel.get() != reinterpret_cast<Panel*>(lParam)) return FALSE;
        panel->window = window;
        panel->registered = WTSRegisterSessionNotification(window,NOTIFY_FOR_THIS_SESSION) != FALSE;
        for (auto label : {L"5 分钟",L"15 分钟",L"30 分钟",L"60 分钟"}) {
            SendDlgItemMessageW(window,IDC_HX_MINUTES,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(label));
        }
        SendDlgItemMessageW(window,IDC_HX_MINUTES,CB_SETCURSEL,1,0);
        UpdateChoices(*panel);
        return TRUE;
    }
    if (panel->window != window) return FALSE;
    try {
        switch (message) {
        case WM_DRAWITEM:
            if (wParam == IDC_HX_CURSOR && lParam) {
                DrawCursor(*reinterpret_cast<const DRAWITEMSTRUCT*>(lParam));
                return TRUE;
            }
            break;
        case WM_TIMER:
            if (wParam == timer) TickPanel(*panel);
            return TRUE;
        case WM_COMMAND: {
            const int id = LOWORD(wParam);
            if (id == IDCANCEL || id == IDC_HX_REVOKE) {
                SendMessageW(window,WM_CLOSE,0,0);
                return TRUE;
            }
            if (HIWORD(wParam) != BN_CLICKED) break;
            if (panel->channel) {
                const auto state = panel->channel->live.Snapshot();
                const auto& r = state.recording;
                if (r && id == IDC_HX_STOP) r->stop = true;
                if (r && id == IDC_HX_PAUSE && !state.gif && !r->stop &&
                    (r->phase == RecordingPhase::Paused || r->phase == RecordingPhase::Recording)) {
                    r->pause = !r->pause;
                    EnableWindow(GetDlgItem(window,IDC_HX_PAUSE),FALSE);
                }
            } else if (!panel->choosing) {
                if (id == IDC_HX_SELECT) Choose(*panel);
                else if (id == IDC_HX_COPY) CopyConfig(window);
                else if (id == IDC_HX_ENABLE) Enable(*panel);
                else if (id >= IDC_HX_CAPTURE && id <= IDC_HX_POINTER) UpdateChoices(*panel);
            }
            return TRUE;
        }
        case WM_WTSSESSION_CHANGE:
            if (wParam == WTS_SESSION_LOCK || wParam == WTS_REMOTE_DISCONNECT ||
                wParam == WTS_CONSOLE_DISCONNECT) Revoke();
            return TRUE;
        case WM_POWERBROADCAST:
            if (wParam == PBT_APMSUSPEND) Revoke();
            return TRUE;
        case WM_DISPLAYCHANGE:
            panel->area = {};
            if (panel->channel) Revoke();
            else UpdateChoices(*panel);
            return TRUE;
        case WM_CLOSE:
            panel->closing = true;
            if (panel->channel) {
                panel->channel->live.Revoke();
                Label(window,IDC_HX_STATUS,L"访问已停止，正在清理临时文件…");
            } else {
                if (panel->choosing) CloseCaptureOverlay();
                DestroyWindow(window);
            }
            return TRUE;
        case WM_NCDESTROY:
            KillTimer(window,timer);
            if (panel->registered) WTSUnRegisterSessionNotification(window);
            if (panel->channel) panel->channel->live.Revoke();
            panel->window = nullptr;
            active.reset();
            break;
        }
    } catch (...) {
        if (panel->channel) panel->channel->live.Revoke();
        Label(window,IDC_HX_HINT,L"无法建立连接，请检查安装文件。");
        return TRUE;
    }
    return FALSE;
}

} // namespace

bool ShowDialog(HWND owner, Host host) {
    if (active) {
        if (active->window && !active->choosing) SetForegroundWindow(active->window);
        return true;
    }
    auto panel = std::make_shared<Panel>();
    panel->owner = owner;
    panel->host = std::move(host);
    active = panel;
    const auto window = CreateDialogParamW(GetModuleHandleW(nullptr),MAKEINTRESOURCEW(IDD_HONGXIAN),owner,
                                           DialogProc,reinterpret_cast<LPARAM>(panel.get()));
    if (!window) {
        active.reset();
        return false;
    }
    ShowWindow(window,SW_SHOW);
    SetForegroundWindow(window);
    return true;
}

bool HasSession() noexcept {
    return active && active->channel && !active->channel->live.revoked;
}

bool RecordingActive() {
    if (!HasSession()) return false;
    const auto recording = active->channel->live.Snapshot().recording;
    return recording && recording->phase != RecordingPhase::Done;
}

void Revoke() {
    if (active && active->window) SendMessageW(active->window,WM_CLOSE,0,0);
}

void CloseDialog() {
    if (active && active->window) {
        active->closing = true;
        if (active->channel) active->channel->live.Revoke();
        DestroyWindow(active->window);
    }
}

bool HandleMessage(MSG& message) {
    return active && active->window && !active->choosing && IsDialogMessageW(active->window,&message);
}

} // namespace glimpshot::hongxian
