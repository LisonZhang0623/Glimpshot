#include "hongxian_channel.h"
#include "annotation.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <thread>

namespace {
using namespace glimpshot;
using namespace glimpshot::hongxian;

constexpr RECT scope{-400, -100, -80, 100};
constexpr wchar_t historyId[] = L"abcd0123456789abcdef0123456789ab";

Image Synthetic(RECT requested, SIZE output, bool) {
    RECT clipped{};
    if (!IntersectRect(&clipped,&requested,&scope) || !EqualRect(&requested,&clipped)) std::abort();
    const int w = output.cx ? output.cx : requested.right-requested.left;
    const int h = output.cy ? output.cy : requested.bottom-requested.top;
    Image image{w,h,{}};
    image.pixels.resize(static_cast<std::size_t>(w)*h,0xff2764b9u);
    if (w >= 250 && h >= 100) {
        Annotation mark{};
        mark.from = {32,40};
        mark.tool = Tool::Text;
        mark.text = L"Glimpshot 2026";
        mark.color = RGB(255,255,255);
        if (!RenderAnnotations(image,{mark})) std::abort();
    }
    return image;
}

Host Fixture() {
    Host host;
    host.capture = Synthetic;
    host.windowAt = [](POINT) -> RECT { return {-440,-120,-130,50}; };
    host.pin = [](Image image) {
        return !image.Empty() && image.width == 320 && image.height == 200 &&
               image.pixels[10*320+10] == 0xff000000u;
    };
    host.list = [] {return std::vector<HistoryItem>{{historyId,320,200,{}}};};
    host.history = [](const std::wstring& id) { return id == historyId ? Synthetic(scope,{},false) : Image{}; };
    return host;
}
} // namespace

int main() {
    // The integration test supplies its own private directory to both child
    // processes. Never attach this synthetic session to the user's instance.
    wchar_t root[32768]{},expected[32768]{};
    if (!GetEnvironmentVariableW(L"LOCALAPPDATA",root,32768) ||
        !GetEnvironmentVariableW(L"GLIMPSHOT_FIXTURE_ROOT",expected,32768) ||
        std::wcscmp(root,expected)!=0 || !std::filesystem::exists(std::filesystem::path(root)/L"fixture-only")) return 1;
    unsigned mask = Capture | Window | Ocr | Color | Pin | History | Annotate | Gif | Video | Pointer;
    // This fixture links only synthetic_audio.cpp, never the WASAPI provider.
    wchar_t audioMode[2]{};
    if (GetEnvironmentVariableW(L"GLIMPSHOT_SYNTHETIC_AUDIO",audioMode,2) == 1 && audioMode[0] == L'1')
        mask |= Microphone | SystemAudio;
    Channel link({scope,mask,NowMs()+60000,GetTickCount64()+60000},Fixture());
    std::atomic_bool stop{};
    std::thread input([&stop] { std::getchar(); stop = true; });
    bool ready = false;
    while (!stop && !link.live.finished) {
        link.live.Pump();
        if (!ready && link.live.connected) {
            std::puts("ready");
            std::fflush(stdout);
            ready = true;
        }
        Sleep(4);
    }
    link.live.Revoke();
    if (!stop) {
        std::fputs("Native channel terminated before shutdown.\n",stderr);
        std::exit(2);
    }
    input.join();
    return ready ? 0 : 3;
}
