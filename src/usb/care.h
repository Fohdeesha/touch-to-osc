#pragma once

#include "config/config.h"
#include "core/budget.h"
#include "core/log.h"
#include "core/worker.h"
#include "usb/hub.h"
#include "usb/port.h"
#include "usb/recovery.h"

#include <atomic>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace tto {

class UsbCare {
public:
    static constexpr size_t kNoScreen = SIZE_MAX;
    struct Hooks {
        std::function<void(size_t screen, log::Level level, const std::string& text)> say;
        std::function<void(size_t screen, const std::string& port)> moved;
        // called on the thread that did the job
        std::function<void()> done;
    };
    struct Seen {
        bool enabled = true;
        bool connected = false;
        std::string usb_port;
    };

    UsbCare(const std::vector<DeviceConfig>& screens, const std::string& prefix, const std::string& test_tree, std::string marker, Hooks hooks);

    void set_last_port(size_t screen, const std::string& port) { screens_[screen].last_port = port; }
    void finish_old_reset(Nanos now);
    void config_changed(size_t screen, const DeviceConfig& to);

    void look(Nanos now, const std::vector<Seen>& seen);
    void collect(Nanos now, bool go_on = true);
    Status ask_reset(size_t screen, const std::string& by, Nanos now);

    bool reset_asked() const;
    bool resetting() const;
    void end() { ending_->store(true); }
    bool wait_idle(Nanos max) const { return worker_.wait_idle(max); }

    std::string watched_port(size_t screen) const;
    const char* port_state(size_t screen) const { return screens_[screen].watching ? port_state_text(screens_[screen].port) : ""; }
    uint64_t resets(size_t screen) const { return screens_[screen].resets; }
    std::string explain(size_t screen, const std::string& reader_says) const;
    std::vector<std::string> faults(size_t screen) const {
        const auto& f = screens_[screen].fault;
        return f ? std::vector<std::string>{f->text} : std::vector<std::string>();
    }
    std::vector<std::string> faults() const;
    std::string reset_drops(size_t screen) const;

private:
    struct Fault {
        enum class Kind { other, unbound, absent };
        std::string text;
        std::string hub;
        Kind kind = Kind::other;
        Nanos tried_at = 0;
        bool operator==(const Fault& o) const { return hub == o.hub && text == o.text; }
    };
    struct Screen {
        DeviceConfig config;
        Seen seen;
        std::string last_port;
        UsbRecovery recovery;
        bool watching = false;
        PortState port = PortState::unknown;
        std::string port_why;
        uint64_t resets = 0;
        std::string held_by;
        std::optional<Fault> fault;
    };
    struct Job {
        enum class Kind { check, reset, repair } kind = Kind::check;
        enum class State { waiting, at_work, done, left_out };
        std::atomic<State> state{State::waiting};
        bool begin_said = false;
        Nanos queued = 0;
        std::vector<std::pair<size_t, UsbPortRef>> ports;
        std::vector<PortReading> readings;
        std::string asked_by;
        // these two say so when the work itself does not get to its end
        ResetReport report{ResetReport::Outcome::failed, "a USB reset was cut short by an internal error", {}, 0};
        std::string hub;
        bool from_an_earlier_run = false;
        Status repaired = err("an internal error");
    };

    Nanos sped_up(Nanos t) const { return t / speedup_; }
    std::optional<UsbPortRef> port_of(const Screen& s) const;
    bool is_watchable(const Screen& s) const { return s.config.usb_recovery && s.seen.enabled && !s.seen.connected && port_of(s); }
    void say(size_t screen, log::Level level, const std::string& text) const { hooks_.say(screen, level, screens_[screen].config.id + text); }

    bool begin(std::shared_ptr<Job> job, std::function<void(Job&)> work);
    bool begin_reset(size_t screen, const UsbPortRef& ref, const std::string& by, Nanos now);
    void begin_repair(const std::string& hub, bool from_an_earlier_run, Nanos now);
    void check_ports(Nanos now);
    void note_reading(size_t screen, const std::string& port, const PortReading& r, Nanos now);
    void reset_ended(const Job& job, Nanos now);
    void repair_ended(const Job& job, Nanos now);
    void screen_reads(size_t screen, Nanos now);
    Fault fault_of(const std::string& text, const std::string& hub, Nanos now) const;
    void look_at_fault(std::optional<Fault>& fault, size_t screen, Nanos now);
    void clear_fault(std::optional<Fault>& fault, size_t screen, const std::string& why);
    static void forget_fault(Screen& s);
    std::string stuck_text(size_t screen) const;

    std::vector<Screen> screens_;
    std::string prefix_;
    UsbPaths paths_;
    int speedup_ = 1;
    std::string marker_;
    Hooks hooks_;
    std::deque<std::shared_ptr<Job>> jobs_;
    std::shared_ptr<std::atomic<bool>> ending_ = std::make_shared<std::atomic<bool>>(false);
    std::vector<std::optional<Fault>> old_faults_;
    std::optional<size_t> due_;
    Budget asked_;
    Budget check_failures_{60 * kSec, 5, 600 * kSec};
    Worker worker_{"usb"};
};

}
