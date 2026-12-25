#pragma once

#include "control/announcer.h"
#include "control/events.h"
#include "control/host_budgets.h"
#include "control/modes.h"
#include "control/receivers.h"
#include "control/report.h"
#include "control/restarter.h"
#include "control/screen_watch.h"
#include "control/screens.h"
#include "control/settings_store.h"
#include "control/wire.h"
#include "core/net.h"
#include "usb/care.h"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace tto {

class Commands {
public:
    struct Uses {
        SettingsStore& settings;
        Receivers& receivers;
        Events& events;
        Screens& screens;
        UsbCare& usb;
        Modes& modes;
        ScreenWatch& watch;
        Restarter& restarter;
        Report& report;
        Announcer& announcer;
    };
    struct Outcome {
        bool ok = true;
        std::string note;
        bool later = false;
    };

    explicit Commands(Uses use) : use_(use), prefix_(use.report.prefix()) {}

    Outcome run(const osc::Message& m, const Address& from, Nanos now);
    bool only_asks(const std::string& at) const;
    std::optional<Outcome> restart_checked(Nanos now);
    bool restarts() const { return restarts_; }
    void expire_leases(Nanos now);
    osc::Message here(bool allowed) const;

    struct Call {
        const Args& args;
        const Address& from;
        size_t screen;
        Nanos now;
    };
    struct Parameter {
        const char* name;
        const char* type;
        const char* range = nullptr;
    };
    struct Command {
        const char* address;
        Outcome (Commands::*run)(const Call&);
        bool only_asks = false;
        const char* label = nullptr;
        std::vector<Parameter> parameters = {};
        std::function<std::string(const Commands&, size_t screen)> confirm = nullptr;
        const char* help = nullptr;
    };
    static const std::vector<Command>& table();

private:
    struct Pending {
        Address from;
        std::optional<SettingsStore::Change> change;
        std::string what;
        std::string then;
    };

    Outcome describe(const Call& c);
    Outcome hello(const Call& c);
    Outcome ping(const Call& c);
    Outcome send_status(const Call& c);
    Outcome subscribe(const Call& c);
    Outcome unsubscribe(const Call& c);
    Outcome identify(const Call& c);
    Outcome calibrate(const Call& c);
    Outcome fit_calibration(const Call& c);
    Outcome usb_reset(const Call& c);
    Outcome restart(const Call& c);
    Outcome allow_host(const Call& c);
    Outcome remove_host(const Call& c);
    Outcome add_destination(const Call& c);
    Outcome remove_destination(const Call& c);
    Outcome add_device(const Call& c);
    Outcome remove_device(const Call& c);
    Outcome forget_setting(const Call& c);

    Outcome set_device(const std::string& name, const Call& c);
    Outcome set_global(const GlobalSetting& s, const Call& c);
    Outcome unknown(const std::vector<std::string>& parts) const;

    // the config it goes by is replaced in here, so nothing of that is handed over by reference
    Outcome commit(Overrides next, const Call& c, std::string what, std::string device = std::string(), std::string then = std::string());
    void take_effect(const Config& before, Nanos now);
    void lease_ended(const Address& of, const std::string& why, Nanos now);
    Outcome begin_restart(Pending p, Nanos now);

    std::string address(const std::string& rest) const { return prefix_ + "/" + rest; }
    const Config& config() const { return use_.settings.now(); }

    Uses use_;
    std::string prefix_;
    HostBudgets descriptions_{500 * kMs};
    HostBudgets status_requests_{200 * kMs};
    std::optional<Pending> pending_;
    bool restarts_ = false;
};

}
