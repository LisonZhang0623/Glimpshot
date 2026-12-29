#pragma once

namespace glimpshot::fixture {

enum class Failure { None, DenyMicrophone, NoPlayback, StartMicrophone, DisconnectPlayback };

struct Source {
    unsigned opens{}, starts{}, stops{}, polls{};
    bool running{};
};

struct AudioState {
    Failure failure{};
    Source playback, microphone;
    int devices{};
};

extern AudioState audio;

} // namespace glimpshot::fixture
