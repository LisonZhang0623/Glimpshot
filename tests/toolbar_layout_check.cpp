#include "toolbar_layout.h"

#include <algorithm>
#include <cstdlib>
#include <iostream>

namespace {

void Require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

bool SameLayout(const glimpshot::ToolbarLayout& left, const glimpshot::ToolbarLayout& right) {
    return left.order == right.order && left.visible == right.visible;
}

} // namespace

int main() {
    using namespace glimpshot;
    Require(SameLayout(ReadToolbarLayout(L""), kDefaultToolbarLayout), "missing setting changed defaults");
    Require(SameLayout(ReadToolbarLayout(L"1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,19,18"), kDefaultToolbarLayout),
            "v1.2.0 toolbar lost the order of output actions");
    const auto migrated = ReadToolbarLayout(L"-19,3,1,18");
    Require(migrated.order[0] == ToolbarAction::Gif &&
            !migrated.visible[static_cast<std::size_t>(ToolbarAction::Gif)] &&
            migrated.visible[static_cast<std::size_t>(ToolbarAction::Video)] &&
            migrated.order.back() == ToolbarAction::Cancel &&
            std::count(migrated.order.begin(), migrated.order.end(), ToolbarAction::Video) == 1,
            "new recording button disturbed existing settings");

    auto custom = kDefaultToolbarLayout;
    std::rotate(custom.order.begin(), custom.order.begin() + 10, custom.order.end());
    custom.visible[static_cast<std::size_t>(ToolbarAction::Color)] = false;
    custom.visible[static_cast<std::size_t>(ToolbarAction::Cancel)] = false;
    Require(SameLayout(ReadToolbarLayout(SerializeToolbarLayout(custom)), custom),
            "reordered and hidden actions did not round-trip");

    custom.visible.fill(false);
    Require(SameLayout(ReadToolbarLayout(SerializeToolbarLayout(custom)), custom),
            "hidden toolbar did not round-trip");

    const auto partial = ReadToolbarLayout(L"15,-1,2");
    Require(partial.order[0] == ToolbarAction::Save && partial.order[1] == ToolbarAction::Select &&
            partial.order[2] == ToolbarAction::Rectangle && !partial.visible[0] &&
            partial.visible[static_cast<std::size_t>(ToolbarAction::Gif)] &&
            std::count(partial.order.begin(), partial.order.end(), ToolbarAction::Gif) == 1,
            "a partial profile lost an action or appended a duplicate");

    for (const auto invalid : {L"1,1", L"0", L"999999999999999999", L"1,-", L"1,", L"1,,2", L"1,T"}) {
        Require(SameLayout(ReadToolbarLayout(invalid), kDefaultToolbarLayout), "invalid setting partially applied");
    }
    std::cout << "Passed: toolbar defaults, ordering, visibility, and profile migration.\n";
}
