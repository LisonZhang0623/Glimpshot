#include "hongxian_channel.h"
#include "resources.h"

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Data.Json.h>

#include <array>
#include <filesystem>
#include <stdexcept>
#include <utility>

#pragma comment(lib, "windowsapp.lib")

namespace glimpshot::hongxian {
namespace {

struct Handle {
    HANDLE value{};
    Handle() = default;
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { Reset(); }
    void Reset() {
        if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value);
        value = nullptr;
    }
};

struct AttributeList {
    std::vector<BYTE> storage;
    LPPROC_THREAD_ATTRIBUTE_LIST list{};
    ~AttributeList() { if (list) DeleteProcThreadAttributeList(list); }

    bool Set(std::array<HANDLE, 3>& handles) {
        SIZE_T size{};
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        if (!size) return false;
        storage.resize(size);
        auto* data = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if (!InitializeProcThreadAttributeList(data, 1, 0, &size)) return false;
        list = data;
        return UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
            handles.data(), sizeof(handles), nullptr, nullptr) != FALSE;
    }
};

class Child {
public:
    Handle process;
    ~Child() {
        input_.Reset(); // EOF revokes the Go channel, including on parent process exit.
        output_.Reset();
        if (process.value && WaitForSingleObject(process.value, 3000) == WAIT_TIMEOUT) {
            // Only the child created by this session can be terminated here.
            TerminateProcess(process.value, 1);
            WaitForSingleObject(process.value, 1000);
        }
    }

    bool Start(const std::wstring& helper) {
        SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
        Handle read, write, errors, thread;
        if (!CreatePipe(&read.value, &input_.value, &sa, 65536) ||
            !CreatePipe(&output_.value, &write.value, &sa, 65536) ||
            !SetHandleInformation(input_.value, HANDLE_FLAG_INHERIT, 0) ||
            !SetHandleInformation(output_.value, HANDLE_FLAG_INHERIT, 0)) return false;
        errors.value = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                   &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (errors.value == INVALID_HANDLE_VALUE) return false;

        std::array handles{read.value, write.value, errors.value};
        AttributeList attributes;
        if (!attributes.Set(handles)) return false;
        STARTUPINFOEXW start{};
        start.StartupInfo.cb = sizeof(start);
        start.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        start.StartupInfo.hStdInput = read.value;
        start.StartupInfo.hStdOutput = write.value;
        start.StartupInfo.hStdError = errors.value;
        start.lpAttributeList = attributes.list;
        PROCESS_INFORMATION pi{};
        auto cmd = L"\"" + helper + L"\" --desktop";
        const auto cwd = std::filesystem::path(helper).parent_path();
        if (!CreateProcessW(helper.c_str(), cmd.data(), nullptr, nullptr, TRUE,
                CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, cwd.c_str(), &start.StartupInfo, &pi)) return false;
        thread.value = pi.hThread;
        process.value = pi.hProcess;
        return true;
    }

    bool Send(std::string text) {
        text.push_back('\n');
        DWORD count{};
        return text.size() <= (2u << 20) && WriteFile(input_.value, text.data(), static_cast<DWORD>(text.size()),
                                                      &count, nullptr) && count == text.size();
    }

    std::string Read(const Live& live, ULONGLONG timeout = 0) {
        std::array<char,8192> bytes{};
        while (live.Active() && (!timeout || GetTickCount64() < timeout)) {
            const auto end = buffered_.find('\n');
            if (end != std::string::npos) {
                auto line = buffered_.substr(0, end);
                buffered_.erase(0, end + 1);
                return line;
            }
            DWORD available{};
            if (!PeekNamedPipe(output_.value, nullptr, 0, nullptr, &available, nullptr)) break;
            if (!available) {
                if (WaitForSingleObject(process.value, 25) != WAIT_TIMEOUT) break;
                continue;
            }
            DWORD read{};
            if (!ReadFile(output_.value, bytes.data(), std::min<DWORD>(available, static_cast<DWORD>(bytes.size())),
                          &read, nullptr) || !read) break;
            buffered_.append(bytes.data(), read);
            if (buffered_.size() > (512u << 10)) break;
        }
        return {};
    }

private:
    Handle input_, output_;
    std::string buffered_;
};

void Communicate(Live& live) {
    Child child;
    const auto helper = HelperPath();
    if (helper.empty() || !child.Start(helper)) {
        live.error = L"找不到或无法启动 Glimpshot-MCP.exe，请完整解压同一版本的便携包。";
        return;
    }
    // Live::Active also runs on the UI and recorder threads. Keep a separate
    // wait handle alive until all of them have stopped observing this grant.
    HANDLE waitHandle{};
    if (!DuplicateHandle(GetCurrentProcess(), child.process.value, GetCurrentProcess(),
                         &waitHandle, SYNCHRONIZE, FALSE, 0)) return;
    live.peer = waitHandle;
    const auto hello = "{\"protocol\":1,\"permissions\":" + std::to_string(live.grant.permissions)
        + ",\"expires\":" + std::to_string(live.grant.expires) + "}";
    if (!child.Send(hello)) return;
    const auto response = child.Read(live, GetTickCount64() + 10000);
    if (response.empty()) return;
    using winrt::Windows::Data::Json::JsonObject;
    const auto ready = JsonObject::Parse(winrt::to_hstring(response));
    if (!ready.GetNamedBoolean(L"ready") || ready.GetNamedNumber(L"protocol") != 1 ||
        ready.GetNamedString(L"version") != GLIMPSHOT_VERSION_WIDE) {
        live.error = L"红线辅助程序版本不匹配，请把主程序与辅助程序一同更新。";
        return;
    }
    const std::wstring id(ready.GetNamedString(L"session"));
    const std::wstring directory(ready.GetNamedString(L"directory"));
    const std::filesystem::path root(directory);
    if (!root.is_absolute() || root.filename() != L"session-" + id || !std::filesystem::is_directory(root)) return;

    Tools tools(live, id, directory);
    live.connected = true;
    while (live.Active()) {
        auto line = child.Read(live);
        if (line.empty()) break;
        const auto reply = tools.Dispatch(line);
        if (!live.Active() || reply.empty() || !child.Send(reply)) break;
    }
    live.connected = false;
}

void Run(Live& live) noexcept {
    bool apartment = false;
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        apartment = true;
        Communicate(live);
    } catch (...) {
        // An invalid or interrupted protocol must fail closed, without logging data.
    }
    live.connected = false;
    if (apartment) winrt::uninit_apartment();
    live.finished = true;
}

} // namespace

std::wstring HelperPath() {
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length >= path.size()) return {};
    path.resize(length);
    return (std::filesystem::path(path).parent_path() / L"Glimpshot-MCP.exe").wstring();
}

Channel::Channel(Grant grant, Host host)
    : live(grant, std::move(host)), worker_(Run, std::ref(live)) {}

Channel::~Channel() {
    live.Revoke();
    if (worker_.joinable()) worker_.join();
}

} // namespace glimpshot::hongxian
