#pragma once

#include "config/kept_file.h"
#include "control/modes.h"
#include "control/packets.h"
#include "control/receivers.h"
#include "control/screen_watch.h"
#include "control/screens.h"
#include "control/settings_store.h"
#include "control/status_feed.h"
#include "control/wire.h"
#include "core/clock.h"
#include "usb/care.h"

#include <cstdint>
#include <set>
#include <string>
#include <vector>

namespace tto {

struct Run {
    int32_t number = 0;
    Nanos started = 0;
    std::string host;
    std::string config_problem;
};

class Report {
public:
    struct Sources {
        const SettingsStore& settings;
        Screens& screens;
        const UsbCare& usb;
        const Modes& modes;
        const Receivers& receivers;
        const ScreenWatch& watch;
        const KeptFile& state_file;
    };
    Report(Run run, Sources from) : run_(std::move(run)), from_(from), prefix_(from.settings.now().osc.prefix) {}

    const Run& run() const { return run_; }
    const std::string& prefix() const { return prefix_; }
    std::vector<StatusPart> status(Nanos now);
    std::vector<Group> counters(Nanos now);
    std::vector<Group> alive(int32_t counter, int32_t status_number, Nanos now);
    bool has(const std::string& address);

private:
    struct Health {
        std::vector<std::string> faults;
        std::vector<std::string> warnings;
        std::string level() const { return !faults.empty() ? "fault" : !warnings.empty() ? "warning" : "ok"; }
        void add(const Health& h);
    };
    osc::Message says(const std::string& address, Args args) const { return {prefix_ + "/" + address, std::move(args)}; }
    Group says_health(const std::string& under, const Health& h) const;
    const DeviceConfig& device(size_t screen) const { return from_.settings.now().devices[screen]; }

    Health health_of(size_t screen, Nanos now);
    Health health_beside_screens(Nanos now) const;
    std::string state_of(size_t screen);
    std::string reason_of(size_t screen);
    std::string turned_off_by(const DeviceConfig& d) const;
    void add_screen(size_t screen, Nanos now, std::vector<StatusPart>& out);

    Run run_;
    Sources from_;
    std::string prefix_;
    std::set<std::string> addresses_;
};

}
