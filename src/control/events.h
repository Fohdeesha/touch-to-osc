#pragma once

#include "control/receivers.h"
#include "core/budget.h"
#include "core/clock.h"
#include "core/log.h"

#include <cstdint>
#include <map>
#include <string>

namespace tto {

// A cause that keeps coming reaches receivers ten times in a row, then once a second; the journal gets sixty lines of it, then one a minute.
class Events {
public:
    Events(Receivers& receivers, std::string address) : receivers_(receivers), address_(std::move(address)) {}

    void say(const std::string& cause, log::Level level, const std::string& kind, const std::string& text, const std::string& device = std::string());
    void send(const std::string& kind, const std::string& text, log::Level level, const std::string& device);
    void report_held_back(Nanos now);

private:
    struct Cause {
        Budget events{0, 10, kSec};
        Budget lines{0, 60, 60 * kSec};
        std::string kind;
        std::string device;
        log::Level level = log::Level::notice;
        uint64_t held_back = 0;
    };
    void log_line(Cause& c, log::Level level, const std::string& line, Nanos now);

    Receivers& receivers_;
    std::string address_;
    std::map<std::string, Cause> causes_;
};

}
