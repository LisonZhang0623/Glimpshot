#include "update_check.h"
#include "resources.h"

#include <winhttp.h>

#include <array>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <string_view>

namespace glimpshot {
namespace {

constexpr wchar_t kHost[] = L"github.com";
constexpr wchar_t kLatestRelease[] = L"/LisonZhang0623/Glimpshot/releases/latest";
constexpr std::wstring_view kOrigin = L"https://github.com";
constexpr std::wstring_view kTagPath = L"/LisonZhang0623/Glimpshot/releases/tag/";
using Version = std::array<unsigned, 3>;
using InternetHandle = std::unique_ptr<void, decltype(&WinHttpCloseHandle)>;

struct UpdateRequest {
    HWND recipient;
    UINT resultMessage;
    DWORD recipientThread;
    Version installed;
};

constexpr std::optional<unsigned> ParseNumber(std::wstring_view text) {
    if (text.empty() || (text.size() > 1 && text.front() == L'0')) {
        return std::nullopt;
    }
    unsigned value = 0;
    for (const wchar_t character : text) {
        if (character < L'0' || character > L'9') {
            return std::nullopt;
        }
        const auto digit = static_cast<unsigned>(character - L'0');
        if (value > (std::numeric_limits<unsigned>::max() - digit) / 10) {
            return std::nullopt;
        }
        value = value * 10 + digit;
    }
    return value;
}

constexpr std::optional<Version> ParseStableTag(std::wstring_view tag) {
    if (!tag.starts_with(L'v')) {
        return std::nullopt;
    }
    tag.remove_prefix(1);
    const auto firstDot = tag.find(L'.');
    if (firstDot == std::wstring_view::npos) {
        return std::nullopt;
    }
    const auto secondDot = tag.find(L'.', firstDot + 1);
    if (secondDot == std::wstring_view::npos) {
        return std::nullopt;
    }
    const auto major = ParseNumber(tag.substr(0, firstDot));
    const auto minor = ParseNumber(tag.substr(firstDot + 1, secondDot - firstDot - 1));
    const auto patch = ParseNumber(tag.substr(secondDot + 1));
    if (!major || !minor || !patch) {
        return std::nullopt;
    }
    return Version{*major, *minor, *patch};
}

bool BeginsWith(std::wstring_view text, std::wstring_view prefix) {
    const auto length = static_cast<int>(prefix.size());
    return text.size() >= prefix.size() &&
           CompareStringOrdinal(text.data(), length, prefix.data(), length, TRUE) == CSTR_EQUAL;
}

std::optional<Version> VersionFromLocation(std::wstring_view location) {
    if (BeginsWith(location, kOrigin)) {
        location.remove_prefix(kOrigin.size());
    }
    if (!BeginsWith(location, kTagPath)) {
        return std::nullopt;
    }
    return ParseStableTag(location.substr(kTagPath.size()));
}

std::optional<Version> LatestVersion() {
    const InternetHandle session(WinHttpOpen(L"Glimpshot update check", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0), WinHttpCloseHandle);
    if (!session || !WinHttpSetTimeouts(session.get(), 1500, 2500, 2500, 3000)) {
        return std::nullopt;
    }
    DWORD connectRetries = 1;
    if (!WinHttpSetOption(session.get(), WINHTTP_OPTION_CONNECT_RETRIES, &connectRetries, sizeof(connectRetries))) {
        return std::nullopt;
    }
    const InternetHandle connection(WinHttpConnect(session.get(), kHost, INTERNET_DEFAULT_HTTPS_PORT, 0),
                                    WinHttpCloseHandle);
    if (!connection) {
        return std::nullopt;
    }
    const InternetHandle request(WinHttpOpenRequest(connection.get(), L"GET", kLatestRelease, nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE), WinHttpCloseHandle);
    if (!request) {
        return std::nullopt;
    }
    DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    DWORD logonPolicy = WINHTTP_AUTOLOGON_SECURITY_LEVEL_HIGH;
    if (!WinHttpSetOption(request.get(), WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy)) ||
        !WinHttpSetOption(request.get(), WINHTTP_OPTION_AUTOLOGON_POLICY, &logonPolicy, sizeof(logonPolicy)) ||
        !WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.get(), nullptr)) {
        return std::nullopt;
    }
    DWORD status = 0;
    DWORD statusSize = sizeof(status);
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX) ||
        (status != 301 && status != 302 && status != 303 && status != 307 && status != 308)) {
        return std::nullopt;
    }
    // The public releases/latest link redirects to a stable tag. We need only its Location header.
    std::array<wchar_t, 256> location{};
    DWORD locationSize = static_cast<DWORD>(sizeof(location));
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX,
                             location.data(), &locationSize, WINHTTP_NO_HEADER_INDEX) ||
        location.back() != L'\0') {
        return std::nullopt;
    }
    return VersionFromLocation(location.data());
}

DWORD WINAPI RunUpdateCheck(void* parameter) {
    const std::unique_ptr<UpdateRequest> request(static_cast<UpdateRequest*>(parameter));
    const auto latest = LatestVersion();
    UpdateResult result = UpdateResult::Unavailable;
    if (latest) {
        const bool newer = GLIMPSHOT_PRERELEASE ? *latest >= request->installed : *latest > request->installed;
        result = newer ? UpdateResult::Available : UpdateResult::Current;
    }

    DWORD process = 0;
    if (GetWindowThreadProcessId(request->recipient, &process) == request->recipientThread &&
        process == GetCurrentProcessId()) {
        PostMessageW(request->recipient, request->resultMessage, static_cast<WPARAM>(result), 0);
    }
    return 0;
}

}  // namespace

bool StartUpdateCheck(HWND recipient, UINT resultMessage, unsigned major, unsigned minor, unsigned patch) {
    DWORD process = 0;
    const DWORD thread = GetWindowThreadProcessId(recipient, &process);
    if (!thread || process != GetCurrentProcessId() || resultMessage < WM_APP || resultMessage >= 0x10000u) {
        return false;
    }
    auto* request = new (std::nothrow) UpdateRequest{recipient, resultMessage, thread, {major, minor, patch}};
    if (!request) {
        return false;
    }
    if (!QueueUserWorkItem(RunUpdateCheck, request, WT_EXECUTELONGFUNCTION)) {
        delete request;
        return false;
    }
    return true;
}

}  // namespace glimpshot
