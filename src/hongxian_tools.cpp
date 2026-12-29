#include "hongxian_tools.h"

#include "annotation.h"
#include "gif_encoder.h"
#include "ocr.h"
#include "resources.h"

#include <dwmapi.h>
#include <objbase.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Data.Json.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cwchar>
#include <deque>
#include <future>
#include <thread>
#include <utility>

#pragma comment(lib, "windowsapp.lib")

namespace glimpshot::hongxian {

std::int64_t NowMs() noexcept {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

std::wstring NewId() {
    GUID id{};
    if (FAILED(CoCreateGuid(&id))) return {};
    const auto* bytes = reinterpret_cast<const BYTE*>(&id);
    std::wstring result;
    constexpr wchar_t digits[] = L"0123456789abcdef";
    for (size_t i = 0; i < sizeof(id); ++i) {
        result += digits[bytes[i] >> 4];
        result += digits[bytes[i] & 15];
    }
    return result;
}

RECT VisibleWindowAt(POINT point) noexcept {
    const auto window = GetAncestor(WindowFromPoint(point), GA_ROOT);
    RECT bounds{};
    DWORD process{};
    if (!window || !IsWindowVisible(window) || IsIconic(window) ||
        !GetWindowThreadProcessId(window, &process) || process == GetCurrentProcessId()) return {};
    if (FAILED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &bounds, sizeof(bounds))) &&
        !GetWindowRect(window, &bounds)) return {};
    return bounds;
}

bool Live::Active() const noexcept {
    const auto process = peer.load();
    return !revoked && NowMs() < grant.expires && GetTickCount64() < grant.deadline &&
           (!process || WaitForSingleObject(process, 0) == WAIT_TIMEOUT);
}

void Live::Revoke() noexcept {
    revoked = true;
    std::scoped_lock guard(lock);
    if (activity.recording) activity.recording->stop = true;
    pending = {};
}

void Live::Pump() {
    std::function<void()> work;
    {
        std::scoped_lock guard(lock);
        work = std::exchange(pending, {});
    }
    if (work && Active()) work();
}

Activity Live::Snapshot() {
    std::scoped_lock guard(lock);
    return activity;
}

namespace {
using namespace winrt::Windows::Data::Json;
using Object = JsonObject;
using Array = JsonArray;
using Value = JsonValue;
using Tick = std::int64_t;
using namespace std::chrono_literals;

struct Denied { const wchar_t* message; };
void Check(bool condition, const wchar_t* message) {
    if (!condition) throw Denied{message};
}

struct Command {
    const wchar_t* name;
    unsigned permission;
    const wchar_t* label;
};

constexpr Command commands[] = {
    {L"glimpshot_status", 0, L"查询授权"},
    {L"glimpshot_capture", Capture, L"区域截图"},
    {L"glimpshot_window", Window, L"窗口截图"},
    {L"glimpshot_ocr", Ocr, L"识别文字"},
    {L"glimpshot_color", Color, L"屏幕取色"},
    {L"glimpshot_pin", Pin, L"贴图"},
    {L"glimpshot_history", History, L"读取历史"},
    {L"glimpshot_annotate", Annotate, L"标注图片"},
    {L"glimpshot_gif", Gif, L"录制 GIF"},
    {L"glimpshot_record_start", Video, L"录制 MP4"},
    {L"glimpshot_record_status", Video | Gif, L"查询录制"},
    {L"glimpshot_record_stop", Video | Gif, L"停止录制"},
    {L"glimpshot_pointer_targets", Pointer, L"查询可用控件"},
    {L"glimpshot_pointer", Pointer, L"虚拟鼠标"}
};

void Text(const Object& o, const wchar_t* key, std::wstring_view value) {
    o.SetNamedValue(key, Value::CreateStringValue(value));
}
void Number(const Object& o, const wchar_t* key, Tick value) {
    o.SetNamedValue(key, Value::CreateNumberValue(static_cast<double>(value)));
}
void Boolean(const Object& o, const wchar_t* key, bool value) {
    o.SetNamedValue(key, Value::CreateBooleanValue(value));
}
std::wstring String(const Object& o, const wchar_t* key) {
    return o.HasKey(key) ? std::wstring(o.GetNamedString(key)) : std::wstring{};
}
LONG Pixel(const Object& o, const wchar_t* key, LONG maximum = 65535) {
    const auto x = o.GetNamedNumber(key);
    Check(std::isfinite(x) && x >= 0 && x <= maximum && std::floor(x) == x, L"坐标或数量超出范围。");
    return static_cast<LONG>(x);
}

void Active(const Live& live, Tick expires) {
    Check(live.Active() && NowMs() < expires, L"访问已停止或请求已过期。");
}

// Posting opaque callbacks under the lock avoids passing pointers in window
// messages. A timed-out callback is never allowed to run a late UI action.
template<class Fn>
auto Ui(Live& live, Tick expires, Fn action) {
    using Task = std::packaged_task<decltype(action())()>;
    auto task = std::make_shared<Task>([&live, expires, action = std::move(action)]() mutable {
        Active(live, expires);
        return action();
    });
    auto result = task->get_future();
    {
        std::scoped_lock guard(live.lock);
        Active(live, expires);
        live.pending = [task] { (*task)(); };
    }
    while (result.wait_for(20ms) != std::future_status::ready) Active(live, expires);
    return result.get();
}

RECT Region(const Object& args, RECT area) {
    const bool crop = args.HasKey(L"width") || args.HasKey(L"height");
    if (!crop && !args.HasKey(L"x") && !args.HasKey(L"y")) return area;
    const LONG x = Pixel(args, L"x"), y = Pixel(args, L"y");
    const LONG width = Pixel(args, L"width"), height = Pixel(args, L"height");
    Check(width && height && x + width <= area.right - area.left && y + height <= area.bottom - area.top,
          L"请求的区域超出本次授权。");
    return {area.left + x, area.top + y, area.left + x + width, area.top + y + height};
}

POINT PointInArea(const Object& args, RECT area) {
    return {area.left + Pixel(args, L"x", area.right - area.left - 1),
            area.top + Pixel(args, L"y", area.bottom - area.top - 1)};
}

std::optional<COLORREF> MarkColor(const Object& mark) {
    if (!mark.HasKey(L"color")) return {};
    auto value = String(mark, L"color");
    Check(value.size() == 7 && value.front() == L'#' &&
          value.find_first_not_of(L"0123456789abcdefABCDEF", 1) == std::wstring::npos, L"颜色需要使用 #RRGGBB。");
    const auto number = std::wcstoul(value.c_str() + 1, nullptr, 16);
    return RGB(number >> 16, (number >> 8) & 255, number & 255);
}

Annotation Mark(const Object& m, const Image& image) {
    Annotation result;
    const auto type = String(m,L"type");
    result.from = {Pixel(m,L"x",image.width - 1),Pixel(m,L"y",image.height - 1)};
    result.color = MarkColor(m);
    if (type == L"text") {
        result.tool = Tool::Text;
        result.text = String(m,L"text");
        Check(!result.text.empty() && result.text.size() <= 512, L"请检查标注文字。");
    } else if (type == L"step") {
        result.tool = Tool::Step;
        result.step = static_cast<unsigned>(Pixel(m,L"step",999));
        Check(result.step != 0, L"编号必须大于零。");
    } else {
        if (type == L"rectangle") result.tool = Tool::Rectangle;
        else if (type == L"arrow") result.tool = Tool::Arrow;
        else if (type == L"pen") result.tool = Tool::Pen;
        else if (type == L"highlight") result.tool = Tool::Highlight;
        else if (type == L"redact") result.tool = Tool::Redact;
        else if (type == L"mosaic") result.tool = Tool::Mosaic;
        else throw Denied{L"未知的标注类型。"};
        result.to = {Pixel(m,L"x2",image.width),Pixel(m,L"y2",image.height)};
    }
    return result;
}

void RecordGif(ScreenRecording& job, ScreenRecording::Capture capture) noexcept {
    try {
        const auto size = GifOutputSize(job.region);
        std::vector<GifFrame> frames;
        frames.reserve(100);
        const auto start = GetTickCount64();
        const auto limit = static_cast<ULONGLONG>(job.durationLimit / 10'000);
        ULONGLONG next = 0;
        unsigned last = 0;
        job.phase = RecordingPhase::Recording;
        while (!job.StopRequested()) {
            const auto now = GetTickCount64() - start;
            if (now >= limit) break;
            job.elapsed = static_cast<Tick>(now * 10000);
            if (now < next) {
                Sleep(10);
                continue;
            }
            next = (now / 100 + 1) * 100;
            auto frame = capture(job.region, size, false);
            if (frame.Empty()) {
                job.problem = L"选区已不可用。";
                break;
            }
            if (GetTickCount64() - start > limit) break;
            if (!frames.empty() && frames.back().image.pixels == frame.pixels) continue;
            const auto current = static_cast<unsigned>(now / 10);
            if (!frames.empty()) frames.back().delayCs = current - last;
            frames.push_back({std::move(frame), 1});
            last = current;
        }
        job.phase = RecordingPhase::Finishing;
        const auto elapsed = std::min(limit, GetTickCount64() - start);
        job.elapsed = static_cast<Tick>(elapsed * 10000);
        if (!frames.empty() && job.permitted()) {
            frames.back().delayCs = std::max(1u, static_cast<unsigned>(elapsed / 10) - last);
            job.saved = EncodeGif(frames, job.path.c_str());
        }
    } catch (...) {
        job.saved = false;
    }
    job.phase = RecordingPhase::Done;
}

struct Artifact {
    std::wstring id, path;
    Image image;
};

constexpr std::size_t maxPixels = 128u * 1024 * 1024 / sizeof(std::uint32_t);

} // namespace

struct Tools::Impl {
    Live& live;
    const std::wstring session, directory;
    std::deque<Artifact> images;
    std::size_t pixels{};
    std::shared_ptr<ScreenRecording> recording;
    std::wstring recordingId;
    bool gif{};
    std::thread recorder;
    struct Clip {
        std::wstring id, path;
        Object completed{nullptr};
    };
    std::deque<Clip> clips;
    std::wstring stopRef, pauseRef;
    bool listedPaused{};
    ULONGLONG refUntil{};

    Impl(Live& owner, std::wstring id, std::wstring folder) :
        live(owner), session(std::move(id)), directory(std::move(folder)) {}

    ~Impl() {
        if (recording) recording->stop = true;
        if (recorder.joinable()) recorder.join();
        for (const auto& item : images) DeleteFileW(item.path.c_str());
        for (const auto& clip : clips) DeleteFileW(clip.path.c_str());
    }

    bool Can(unsigned permission) const noexcept {
        return !permission || (live.grant.permissions & permission) != 0;
    }

    void Available(Tick expires) const {
        Active(live, expires);
        Check(!live.busy, L"掠影正在执行其他采集操作，请稍后再试。");
    }

    Image CaptureArea(RECT area, Tick expires) const {
        Available(expires);
        const Tick width = area.right - area.left, height = area.bottom - area.top;
        Check(width > 0 && height > 0 && width * height <= static_cast<Tick>(maxPixels),
              L"选区过大，请缩小到 128 MiB 以内。");
        auto image = live.host.capture(area, {}, false);
        Check(!image.Empty() && image.width == width && image.height == height, L"无法获取授权区域画面。");
        return image;
    }

    const Image& Find(const Object& args) const {
        const auto id = String(args, L"imageId");
        for (const auto& entry : images) {
            if (entry.id == id) return entry.image;
        }
        throw Denied{L"图片不属于本次授权或已过期，请重新获取。"};
    }

    Object Publish(Image image, Tick expires) {
        Active(live, expires);
        Check(!image.Empty() && image.pixels.size() <= maxPixels, L"无法交付该图片。");
        auto id = NewId();
        Check(!id.empty(), L"无法生成图片编号。");
        const auto path = directory + L"\\" + id + L".png";
        Object out;
        Text(out, L"imageId", id);
        Text(out, L"path", path);
        Number(out, L"width", image.width);
        Number(out, L"height", image.height);
        Number(out, L"expires", live.grant.expires);
        Active(live, expires);
        if (!SaveImageAsPng(image, path.c_str()) || !live.Active() || NowMs() >= expires) {
            DeleteFileW(path.c_str());
            throw Denied{L"无法保存临时图片或授权已过期。"};
        }
        images.push_back({std::move(id), path, std::move(image)});
        pixels += images.back().image.pixels.size();
        while (images.size() > 16 || pixels > maxPixels) {
            pixels -= images.front().image.pixels.size();
            DeleteFileW(images.front().path.c_str());
            images.pop_front();
        }
        return out;
    }

    Object HistoryResult(const Object& args, Tick expires) {
        const auto id = String(args, L"historyId");
        if (!id.empty()) {
            auto image = Ui(live, expires, [read = live.host.history,id] { return read(id); });
            Check(!image.Empty(), L"截图历史已清空、被替换或未启用。");
            return Publish(std::move(image), expires);
        }
        const auto entries = Ui(live, expires, live.host.list);
        Array list;
        for (const auto& entry : entries) {
            Object item;
            Text(item, L"historyId", entry.id);
            Number(item, L"width", entry.width);
            Number(item, L"height", entry.height);
            wchar_t time[30]{};
            std::swprintf(time,std::size(time),L"%02u:%02u:%02u",entry.time.wHour,entry.time.wMinute,entry.time.wSecond);
            Text(item, L"time",time);
            list.Append(item);
        }
        Object out;
        out.SetNamedValue(L"items",list);
        return out;
    }

    Object DescribeRecording() {
        Object out;
        if (!recording) {
            Text(out,L"state",L"idle");
            return out;
        }
        auto& r = *recording;
        const auto phase = r.phase.load();
        Text(out,L"recordingId",recordingId);
        Text(out,L"format",gif ? L"gif" : L"mp4");
        Boolean(out,L"systemAudio",r.systemAudio);
        Boolean(out,L"microphone",r.microphone);
        Number(out,L"elapsedMs",r.elapsed.load()/10000);
        if (phase == RecordingPhase::Done) {
            if (recorder.joinable()) recorder.join();
            Text(out,L"state",r.saved ? L"ready" : L"failed");
            if (r.saved) {
                Text(out,L"path",r.path);
                Number(out,L"expires",live.grant.expires);
            }
            if (!r.problem.empty()) Text(out,L"message",r.saved ? L"采集中断，已保存部分录制。" : L"录制失败，请核对设备、选区与磁盘空间。");
        } else {
            const auto* label = r.stop || phase == RecordingPhase::Finishing ? L"finishing" :
                phase == RecordingPhase::Starting ? L"starting" :
                phase == RecordingPhase::Paused ? L"paused" : L"recording";
            Text(out,L"state",label);
        }
        return out;
    }

    Object Start(const Object& args, bool makeGif, Tick expires) {
        Available(expires);
        Check(!recording || recording->phase == RecordingPhase::Done, L"已有录制任务，请先停止它。");
        if (recorder.joinable()) recorder.join();
        auto job = std::make_shared<ScreenRecording>();
        job->region = Region(args, live.grant.area);
        job->systemAudio = args.GetNamedBoolean(L"systemAudio",false);
        job->microphone = args.GetNamedBoolean(L"microphone",false);
        job->pointer = !makeGif && args.GetNamedBoolean(L"pointer",true);
        Check(!job->systemAudio || (!makeGif && Can(SystemAudio)), L"未授权系统声音。");
        Check(!job->microphone || (!makeGif && Can(Microphone)), L"未授权麦克风。");
        Check(makeGif || VideoOutputSize(job->region).cx, L"MP4 选区过小或过窄。");
        const long seconds = args.HasKey(L"seconds") ? Pixel(args,L"seconds",makeGif ? 10 : 3600) : makeGif ? 10 : 60;
        Check(seconds > 0, L"时长必须大于零。");
        job->durationLimit = seconds * kMediaSecond;
        job->permitted = [owner = &live] { return owner->Active() && !owner->busy; };
        const auto id = NewId();
        Check(!id.empty(), L"无法生成录制编号。");
        job->path = directory + L"\\" + id + (makeGif ? L".gif" : L".mp4");
        Available(expires);
        if (!clips.empty()) clips.back().completed = DescribeRecording();
        clips.push_back({id,job->path});
        while (clips.size() > 4) {
            DeleteFileW(clips.front().path.c_str());
            clips.pop_front();
        }
        stopRef.clear();
        pauseRef.clear();
        recordingId = id;
        recording = job;
        gif = makeGif;
        {
            std::scoped_lock guard(live.lock);
            live.activity.recording = job;
            live.activity.gif = makeGif;
            live.activity.pointerTarget = 0;
        }
        try {
            Available(expires);
            recorder = std::thread([job,makeGif,expires,capture = live.host.capture] {
                if (job->StopRequested() || NowMs() >= expires) {
                    job->phase = RecordingPhase::Done;
                    return;
                }
                if (makeGif) RecordGif(*job,capture);
                else job->Run(capture);
            });
        } catch (...) {
            job->phase = RecordingPhase::Done;
            throw;
        }
        return DescribeRecording();
    }

    bool InteractiveRecording() const {
        return recording && !recording->stop && (recording->phase == RecordingPhase::Recording ||
                                                 recording->phase == RecordingPhase::Paused);
    }

    Object Targets() {
        stopRef.clear();
        pauseRef.clear();
        Array targets;
        if (InteractiveRecording()) {
            refUntil = GetTickCount64() + 30000;
            listedPaused = recording->phase == RecordingPhase::Paused;
            auto add = [&](std::wstring& ref, const wchar_t* label) {
                ref = NewId();
                Check(!ref.empty(), L"无法创建控件引用。");
                Object item;
                Text(item,L"ref",ref);
                Text(item,L"label",label);
                Array actions;
                actions.Append(Value::CreateStringValue(L"move"));
                actions.Append(Value::CreateStringValue(L"click"));
                item.SetNamedValue(L"actions",actions);
                targets.Append(item);
            };
            if (!gif) add(pauseRef,listedPaused ? L"继续录屏" : L"暂停录屏");
            add(stopRef,L"停止录制");
        }
        Object out;
        out.SetNamedValue(L"targets",targets);
        Number(out,L"ttlMs",30000);
        return out;
    }

    Object Point(const Object& args, Tick expires) {
        const auto ref = String(args,L"ref");
        const auto action = String(args,L"action");
        Check(InteractiveRecording() && GetTickCount64() < refUntil && !ref.empty() &&
              (ref == stopRef || (ref == pauseRef && !gif)) &&
              (action == L"move" || action == L"click"), L"控件引用失效或动作不适用，请重新列出控件。");
        const bool pause = ref == pauseRef;
        Check(!pause || (recording->pause == listedPaused &&
              (recording->phase == RecordingPhase::Paused) == listedPaused), L"控件状态已改变。");
        Active(live,expires);
        {
            std::scoped_lock guard(live.lock);
            live.activity.pointerTarget = pause ? 1 : 2;
            live.activity.pointerUntil = GetTickCount64() + 1400;
        }
        if (action == L"click") {
            Active(live,expires);
            if (pause) {
                bool expected = listedPaused;
                Check(recording->pause.compare_exchange_strong(expected,!listedPaused),L"暂停状态已改变。");
            } else recording->stop = true;
            pauseRef.clear();
            stopRef.clear();
        }
        Object out;
        Text(out,L"action",action);
        Text(out,L"target",pause ? L"pauseResume" : L"stop");
        return out;
    }

    Object Status() {
        Object reply;
        Boolean(reply,L"connected",true);
        Text(reply,L"version",GLIMPSHOT_VERSION_WIDE);
        Number(reply,L"expires",live.grant.expires);
        Number(reply,L"width",live.grant.area.right - live.grant.area.left);
        Number(reply,L"height",live.grant.area.bottom - live.grant.area.top);
        Boolean(reply,L"systemAudio",Can(SystemAudio) && Can(Video));
        Boolean(reply,L"microphone",Can(Microphone) && Can(Video));
        Boolean(reply,L"busy",live.busy);
        Array available;
        for (const auto& cmd : commands) {
            if (Can(cmd.permission)) available.Append(Value::CreateStringValue(cmd.name));
        }
        reply.SetNamedValue(L"tools",available);
        if (Can(Gif|Video)) reply.SetNamedValue(L"recording",DescribeRecording());
        return reply;
    }

    Object Execute(std::wstring_view name, const Object& args, Tick expires) {
        const auto area = live.grant.area;
        if (name == L"glimpshot_status") return Status();
        if (name == L"glimpshot_capture") return Publish(CaptureArea(Region(args,area),expires),expires);
        if (name == L"glimpshot_window") {
            const auto point = PointInArea(args,area);
            const auto bounds = live.host.windowAt ? live.host.windowAt(point) : VisibleWindowAt(point);
            RECT clipped{};
            Check(PtInRect(&bounds,point) && IntersectRect(&clipped,&area,&bounds), L"指定位置没有可截图的窗口。");
            auto result = Publish(CaptureArea(clipped,expires),expires);
            Number(result,L"x",clipped.left-area.left);
            Number(result,L"y",clipped.top-area.top);
            return result;
        }
        if (name == L"glimpshot_history") return HistoryResult(args,expires);
        if (name == L"glimpshot_annotate") {
            Image copy = Find(args);
            const auto marks = args.GetNamedArray(L"marks");
            Check(marks.Size() && marks.Size() <= 32, L"每次可以添加 1 到 32 个标注。");
            std::vector<Annotation> annotations;
            for (const auto& item : marks) annotations.push_back(Mark(item.GetObject(), copy));
            Active(live,expires);
            Check(RenderAnnotations(copy,annotations),L"无法完成标注。");
            return Publish(std::move(copy),expires);
        }
        if (name == L"glimpshot_pin") {
            auto image = Find(args);
            const auto pinned = Ui(live,expires,[fn=live.host.pin,image=std::move(image)]() mutable {
                return fn(std::move(image));
            });
            Check(pinned,L"无法创建贴图。");
            Object result;
            Boolean(result,L"pinned",true);
            return result;
        }
        if (name == L"glimpshot_ocr") {
            const auto language = String(args,L"language");
            const auto result = args.HasKey(L"imageId") ? RecognizeText(Find(args),language) :
                RecognizeText(CaptureArea(Region(args,area),expires),language);
            Check(result.status != OcrStatus::NoLanguages,L"请先安装所需的 Windows OCR 语言包。");
            Check(result.status == OcrStatus::Success || result.status == OcrStatus::NoText, L"本机文字识别不可用。");
            Object reply;
            Text(reply,L"text",result.text);
            return reply;
        }
        if (name == L"glimpshot_color") {
            const auto p = PointInArea(args,area);
            const auto image = CaptureArea({p.x,p.y,p.x+1,p.y+1},expires);
            wchar_t rgb[12]{};
            std::swprintf(rgb,std::size(rgb),L"#%06X",image.pixels.front() & 0xffffffu);
            Object reply;
            Text(reply,L"color",rgb);
            return reply;
        }
        if (name == L"glimpshot_gif" || name == L"glimpshot_record_start") {
            return Start(args,name == L"glimpshot_gif",expires);
        }
        if (name == L"glimpshot_record_status" || name == L"glimpshot_record_stop") {
            const bool stop = name == L"glimpshot_record_stop";
            if (stop || args.HasKey(L"recordingId")) {
                const auto id = String(args,L"recordingId");
                if (!stop && id != recordingId) {
                    for (const auto& clip : clips) {
                        if (clip.id == id && clip.completed) return clip.completed;
                    }
                }
                Check(recording && id == recordingId, L"未找到该录制任务。");
            }
            if (stop) {
                Active(live,expires);
                recording->stop = true;
            }
            return DescribeRecording();
        }
        if (name == L"glimpshot_pointer_targets") return Targets();
        if (name == L"glimpshot_pointer") return Point(args,expires);
        throw Denied{L"未知工具。"};
    }

    std::string Dispatch(std::string_view line) {
        const auto request = Object::Parse(winrt::to_hstring(line));
        const auto id = String(request,L"id");
        Check(!id.empty() && String(request,L"session") == session, L"会话已改变。");
        Object response;
        Text(response,L"id",id);
        try {
            const auto expires = static_cast<Tick>(request.GetNamedNumber(L"expires"));
            Active(live,expires);
            const auto name = String(request,L"tool");
            const auto command = std::find_if(std::begin(commands),std::end(commands),
                [&](const Command& cmd) {return name == cmd.name;});
            Check(command != std::end(commands) && Can(command->permission), L"没有对应的操作权限。");
            {
                std::scoped_lock guard(live.lock);
                auto client = String(request,L"client");
                std::erase_if(client, [](wchar_t ch) {
                    return ch < L' ' || (ch >= 0x7f && ch <= 0x9f) || (ch >= 0x200b && ch <= 0x200f) ||
                           (ch >= 0x2028 && ch <= 0x202e) || (ch >= 0x2066 && ch <= 0x2069);
                });
                live.activity.client = client.substr(0,32);
                live.activity.action = command->label;
            }
            auto result = Execute(name,request.GetNamedObject(L"args"),expires);
            Active(live,expires);
            response.SetNamedValue(L"result",result);
        } catch (const Denied& error) {
            Text(response,L"error",error.message);
        } catch (...) {
            Text(response,L"error",L"无法完成请求，请检查参数与应用状态。");
        }
        auto data = winrt::to_string(response.Stringify());
        if (data.size() > (1u<<20)-512) {
            response.Remove(L"result");
            Text(response,L"error",L"结果过大，请缩小区域。");
            return winrt::to_string(response.Stringify());
        }
        return data;
    }
};

Tools::Tools(Live& live, std::wstring session, std::wstring directory)
    : impl_(std::make_unique<Impl>(live,std::move(session),std::move(directory))) {}
Tools::~Tools() = default;
std::string Tools::Dispatch(std::string_view line) { return impl_->Dispatch(line); }

} // namespace glimpshot::hongxian
