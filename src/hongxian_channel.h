#pragma once

#include "hongxian_tools.h"

#include <thread>

namespace glimpshot::hongxian {

class Channel {
public:
    Channel(Grant grant, Host host);
    ~Channel();
    Channel(const Channel&) = delete;
    Channel& operator=(const Channel&) = delete;
    Live live;
private:
    std::thread worker_;
};

std::wstring HelperPath();

} // namespace glimpshot::hongxian
