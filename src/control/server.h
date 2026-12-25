#pragma once

#include "config/config.h"
#include "config/file_writer.h"
#include "config/kept_file.h"
#include "config/settings_file.h"
#include "config/state.h"
#include "control/announcer.h"
#include "control/commands.h"
#include "control/events.h"
#include "control/inbox.h"
#include "control/modes.h"
#include "control/receivers.h"
#include "control/report.h"
#include "control/restarter.h"
#include "control/screen_watch.h"
#include "control/screens.h"
#include "control/settings_store.h"
#include "core/budget.h"
#include "core/fd.h"
#include "core/start_guard.h"
#include "core/worker.h"
#include "usb/care.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace tto {

constexpr int kRestartExit = 100;

class Server {
public:
    struct Start {
        Config config;
        SavedSettings saved;
        std::string config_path;
        std::string config_text;
        std::string config_problem;
        std::string exe;
        StartGuard& guard;
        SysPaths paths;
    };
    explicit Server(Start start);

    int run();

private:
    using Notify = std::shared_ptr<const UniqueFd>;
    static std::function<void()> waker(const Notify& n) {
        return [n] { wake(n->get()); };
    }

    std::string listen();
    void begin();
    // Nothing goes out before the first alive.
    bool has_begun(Nanos now);
    void load_what_was_kept();
    void keep_config_that_worked();
    void take_over_leases(Nanos now);
    void say_what_runs() const;

    bool loop();
    void take_news(Nanos now);
    void take_screens_news(size_t screen, Nanos now);
    void take_unused_screens();
    void tick(Nanos now);
    void every_second(Nanos now);
    [[noreturn]] void end_on_stalled_screen(size_t screen, Nanos since);

    void stop();
    void give_up_restart(const std::string& why);
    static bool wait_while_alive(Nanos max, bool extends_stop, const std::function<bool(Nanos)>& ends);

    Start start_;
    Notify notify_;
    Nanos started_ = 0;
    CarryOver carried_;

    Worker files_;
    FileWriter writer_;
    SettingsStore settings_;
    State state_;
    KeptFile state_file_;
    Receivers receivers_;
    Events events_;
    Screens screens_;
    UsbCare usb_;
    Modes modes_;
    ScreenWatch watch_;
    Restarter restarter_;
    Report report_;
    Announcer announcer_;
    Commands commands_;
    std::optional<Inbox> inbox_;

    UniqueFd timer_;
    UniqueFd signals_;
    Nanos reading_since_ = 0;
    Nanos next_second_ = 0;
    Nanos whole_status_at_ = 0;
    std::vector<uint64_t> lost_events_seen_;
    uint64_t complaints_seen_ = 0;
    Budget complaints_log_{60 * kSec, 1, 60 * kSec};
};

}
