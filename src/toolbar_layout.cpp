#include "toolbar_layout.h"

namespace glimpshot {
namespace {

constexpr std::array kLabels{
    L"框选", L"矩形标注", L"箭头", L"画笔", L"高亮", L"添加文字", L"步骤编号  N",
    L"马赛克", L"实心遮挡", L"标注颜色  C", L"屏幕取色  I", L"放大镜  M", L"撤销  Ctrl+Z",
    L"复制  Enter", L"保存 PNG  Ctrl+S", L"置顶贴图  Ctrl+T", L"识别文字  O", L"取消  Esc",
    L"录制 GIF  G", L"录制视频  V",
};
static_assert(kLabels.size() == kToolbarActionCount);

} // namespace

const wchar_t* ToolbarActionLabel(ToolbarAction action) noexcept {
    const auto index = static_cast<std::size_t>(action);
    return index < kLabels.size() ? kLabels[index] : L"";
}

std::wstring SerializeToolbarLayout(const ToolbarLayout& layout) {
    std::wstring saved;
    for (const auto action : layout.order) {
        if (!saved.empty()) saved += L',';
        const auto index = static_cast<std::size_t>(action);
        if (!layout.visible[index]) saved += L'-';
        saved += std::to_wstring(index + 1);
    }
    return saved;
}

ToolbarLayout ReadToolbarLayout(std::wstring_view saved) noexcept {
    ToolbarLayout layout = kDefaultToolbarLayout;
    std::array<bool, kToolbarActionCount> seen{};
    std::size_t next = 0;
    while (!saved.empty()) {
        const auto separator = saved.find(L',');
        auto token = saved.substr(0, separator);
        const bool hidden = token.starts_with(L'-');
        if (hidden) token.remove_prefix(1);
        unsigned value = 0;
        for (const auto digit : token) {
            if (digit < L'0' || digit > L'9') return kDefaultToolbarLayout;
            value = value * 10 + static_cast<unsigned>(digit - L'0');
            if (value > kToolbarActionCount) return kDefaultToolbarLayout;
        }
        if (!value || seen[value - 1]) return kDefaultToolbarLayout;
        seen[value - 1] = true;
        layout.order[next++] = static_cast<ToolbarAction>(value - 1);
        layout.visible[value - 1] = !hidden;
        if (separator == saved.npos) break;
        saved.remove_prefix(separator + 1);
        if (saved.empty()) return kDefaultToolbarLayout;
    }
    // Keep a trailing Cancel at the end when migrating an older profile.
    const bool cancelLast = next && layout.order[next - 1] == ToolbarAction::Cancel;
    if (cancelLast) --next;
    for (const auto action : kDefaultToolbarLayout.order) {
        if (!seen[static_cast<std::size_t>(action)]) layout.order[next++] = action;
    }
    if (cancelLast) layout.order[next] = ToolbarAction::Cancel;
    return layout;
}

} // namespace glimpshot
