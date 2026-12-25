#pragma once

#include "control/events.h"
#include "control/receivers.h"
#include "control/screens.h"
#include "control/settings_store.h"
#include "core/clock.h"
#include "core/net.h"
#include "core/result.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace tto {

constexpr int kMaxModeSeconds = 60;

class Modes {
public:
    Modes(const SettingsStore& settings, Screens& screens, Receivers& receivers, Events& events)
        : settings_(settings), screens_(screens), receivers_(receivers), events_(events), prefix_(settings.now().osc.prefix), calibrations_(screens.size()) {}

    Status identify(int seconds, const Address& asker, Nanos now);
    Status calibrate(size_t screen, int seconds, const Address& asker, Nanos now);
    bool expire(Nanos now);
    void touched(size_t screen, const ModeTouch& t, Nanos now);

    int identify_seconds(Nanos now) const { return seconds_left(identify_until_, now); }
    int calibrate_seconds(size_t screen, Nanos now) const { return seconds_left(calibrations_[screen].until, now); }

private:
    struct Calibration {
        Nanos until = 0;
        Address asker;
        // each contact whose `down` was reported gets its `up` told to the same host, whoever calibrates by then
        std::map<int32_t, Address> down;
    };
    static int seconds_left(Nanos until, Nanos now) { return until > now ? int((until - now + kSec - 1) / kSec) : 0; }
    void apply(Nanos now);
    std::string busy(Nanos now, std::optional<size_t> but = std::nullopt) const;
    const DeviceConfig& device(size_t screen) const { return settings_.now().devices[screen]; }
    std::string address(const std::string& rest) const { return prefix_ + "/" + rest; }

    const SettingsStore& settings_;
    Screens& screens_;
    Receivers& receivers_;
    Events& events_;
    std::string prefix_;
    Nanos identify_until_ = 0;
    Address identify_asker_;
    std::vector<Calibration> calibrations_;
};

}
