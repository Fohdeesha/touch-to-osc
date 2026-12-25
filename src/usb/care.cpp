#include "usb/care.h"

#include "core/text.h"

#include <algorithm>
#include <exception>
#include <utility>

namespace tto {

namespace {

// A check that takes this long waits for the hub's lock, which the kernel holds for its whole series of tries at setting a device
// up: so it has not given up on the port.
constexpr Nanos kSlowCheck = 200 * kMs;
constexpr Nanos kRepairEvery = 10 * kSec;
constexpr Nanos kAskedEvery = 5 * kSec;

}

UsbCare::UsbCare(const std::vector<DeviceConfig>& screens, const std::string& prefix, const std::string& test_tree, std::string marker, Hooks hooks)
    : prefix_(prefix),
      paths_(usb_paths_under(test_tree)),
      speedup_(test_tree.empty() ? 1 : 10),
      marker_(std::move(marker)),
      hooks_(std::move(hooks)),
      asked_(sped_up(kAskedEvery), 1, sped_up(kAskedEvery)) {
    for (const auto& c : screens) {
        Screen s;
        s.config = c;
        s.recovery = UsbRecovery(speedup_);
        screens_.push_back(std::move(s));
    }
}

std::optional<UsbPortRef> UsbCare::port_of(const Screen& s) const {
    // the one the config names is the only one it is read on, and the last one may be from before that was so
    const auto named = parse_usb_port(s.config.match_port);
    return named ? named : parse_usb_port(s.last_port);
}

std::string UsbCare::watched_port(size_t screen) const {
    auto ref = port_of(screens_[screen]);
    return ref ? ref->path : std::string();
}

std::string UsbCare::reset_drops(size_t screen) const {
    auto ref = port_of(screens_[screen]);
    return "Every device on " + (ref ? usb_target_text(*ref) : std::string("that USB hub")) + " drops for a moment.";
}

void UsbCare::config_changed(size_t screen, const DeviceConfig& to) {
    Screen& s = screens_[screen];
    const DeviceConfig before = std::exchange(s.config, to);
    const bool other_screen = before.match_text() != to.match_text();
    if (other_screen) {
        s.watching = false;
        if (!s.last_port.empty()) {
            s.last_port.clear();
            hooks_.moved(screen, "");
        }
    }
    if (other_screen || before.usb_recovery != to.usb_recovery) s.recovery.start_over();
}

bool UsbCare::begin(std::shared_ptr<Job> job, std::function<void(Job&)> work) {
    // the job outlives this object when the kernel holds it up, so it holds all it needs
    if (!worker_.add([job, work = std::move(work), done = hooks_.done, ending = ending_] {
            // before the look at `ending`: whoever sets that looks at the state next, so one of the two sees the other
            job->state.store(Job::State::at_work);
            const bool goes = !ending->load();
            if (goes) {
                done();
                try {
                    work(*job);
                } catch (const std::exception&) {
                    // out of memory, most likely; the job says already that it failed
                }
            }
            job->state.store(goes ? Job::State::done : Job::State::left_out);
            done();
        }))
        return false;
    jobs_.push_back(std::move(job));
    return true;
}

bool UsbCare::reset_asked() const {
    return std::any_of(jobs_.begin(), jobs_.end(), [](const auto& j) { return j->kind == Job::Kind::reset; });
}

bool UsbCare::resetting() const {
    return std::any_of(jobs_.begin(), jobs_.end(), [](const auto& j) { return j->kind == Job::Kind::reset && j->state.load() == Job::State::at_work; });
}

bool UsbCare::begin_reset(size_t screen, const UsbPortRef& ref, const std::string& by, Nanos now) {
    auto job = std::make_shared<Job>();
    job->kind = Job::Kind::reset;
    job->queued = now;
    job->ports = {{screen, ref}};
    job->asked_by = by;
    return begin(job, [paths = paths_, marker = marker_](Job& j) { j.report = reset_hub_of(j.ports[0].second, paths, marker, j.asked_by.empty()); });
}

void UsbCare::begin_repair(const std::string& hub, bool from_an_earlier_run, Nanos now) {
    auto job = std::make_shared<Job>();
    job->kind = Job::Kind::repair;
    job->queued = now;
    job->hub = hub;
    job->from_an_earlier_run = from_an_earlier_run;
    begin(job, [paths = paths_, marker = marker_](Job& j) { j.repaired = bind_hub(j.hub, paths, marker); });
}

void UsbCare::check_ports(Nanos now) {
    auto job = std::make_shared<Job>();
    job->queued = now;
    for (size_t i = 0; i < screens_.size(); ++i) {
        if (is_watchable(screens_[i])) job->ports.emplace_back(i, *port_of(screens_[i]));
    }
    if (job->ports.empty()) return;
    const bool begun = begin(job, [paths = paths_](Job& j) {
        for (const auto& [screen, ref] : j.ports) {
            const Nanos began = monotonic_ns();
            PortReading r = read_port(ref, paths);
            if (r.state == PortState::stuck && monotonic_ns() - began >= kSlowCheck) r.state = PortState::setting_up;
            j.readings.push_back(std::move(r));
        }
    });
    if (begun || !check_failures_.take(now)) return;
    TTO_ERR("USB ports cannot be looked at: touch-to-osc is out of threads (%llu more like this were left out of the log)",
            (unsigned long long)check_failures_.take_skipped());
}

void UsbCare::collect(Nanos now, bool go_on) {
    while (!jobs_.empty()) {
        const std::shared_ptr<Job> job = jobs_.front();
        const Job::State state = job->state.load();
        if (state == Job::State::waiting) break;
        if (state != Job::State::left_out && !std::exchange(job->begin_said, true) && !job->asked_by.empty())
            say(job->ports[0].first, log::Level::warning,
                ": resetting " + usb_target_text(job->ports[0].second) + " as asked by " + job->asked_by + "; every device on it drops for a moment");
        if (state == Job::State::at_work) break;
        jobs_.pop_front();
        if (state == Job::State::left_out) continue;
        switch (job->kind) {
        case Job::Kind::check:
            for (size_t k = 0; k < job->readings.size(); ++k) note_reading(job->ports[k].first, job->ports[k].second.path, job->readings[k], now);
            break;
        case Job::Kind::reset: reset_ended(*job, now); break;
        case Job::Kind::repair: repair_ended(*job, now); break;
        }
    }
    const std::optional<size_t> due = std::exchange(due_, std::nullopt);
    if (go_on && due && jobs_.empty() && is_watchable(screens_[*due])) begin_reset(*due, *port_of(screens_[*due]), "", now);
}

Status UsbCare::ask_reset(size_t screen, const std::string& by, Nanos now) {
    auto ref = port_of(screens_[screen]);
    if (!ref)
        return err(screens_[screen].config.id +
                   " has not been seen on a USB port since touch-to-osc started and no port is set for it, so there is nothing to reset: " +
                   "plug the screen in again, or set match_port to the USB port it is plugged into, such as 3-3");
    collect(now, false);
    if (reset_asked()) return err("a USB reset is already running; try again in a moment");
    if (Nanos wait = asked_.wait(now))
        return err("a USB reset was asked for a moment ago; the next one is taken in " + std::to_string((wait + kSec - 1) / kSec) +
                   " s (a reset drops every device on that hub for a moment, and the screen needs a few seconds to come back)");
    if (!begin_reset(screen, *ref, by, now)) return err("the reset could not be started (touch-to-osc is out of threads): try again in a moment");
    asked_.take(now);
    return {};
}

void UsbCare::look(Nanos now, const std::vector<Seen>& seen) {
    for (size_t i = 0; i < screens_.size(); ++i) {
        Screen& s = screens_[i];
        s.seen = seen[i];
        if (s.seen.connected) screen_reads(i, now);
        if (is_watchable(s)) continue;
        s.watching = false;
        if (s.seen.connected) continue;
        s.recovery.start_over();
        if (!s.seen.enabled && s.fault && s.fault->kind == Fault::Kind::other)
            clear_fault(s.fault, i, "the screen is turned off, so the USB reset that failed no longer matters");
    }
    for (size_t i = 0; i < screens_.size(); ++i) look_at_fault(screens_[i].fault, i, now);
    for (auto& f : old_faults_) look_at_fault(f, kNoScreen, now);
    old_faults_.erase(std::remove(old_faults_.begin(), old_faults_.end(), std::nullopt), old_faults_.end());
    if (jobs_.empty()) return check_ports(now);
    const Job& at_work = *jobs_.front();
    if (at_work.kind != Job::Kind::check || at_work.state.load() != Job::State::at_work || now - at_work.queued < kSlowCheck) return;
    for (const auto& [screen, ref] : at_work.ports) note_reading(screen, ref.path, {PortState::setting_up, ""}, now);
}

void UsbCare::screen_reads(size_t screen, Nanos now) {
    Screen& s = screens_[screen];
    if (!s.seen.usb_port.empty() && s.last_port != s.seen.usb_port) {
        s.last_port = s.seen.usb_port;
        if (auto ref = port_of(s))
            say(screen, log::Level::notice,
                " is on USB port " + ref->path + "; a USB reset for it resets " + usb_target_text(*ref) +
                    " (sudo touch-to-osc --list names what else is on it)");
        hooks_.moved(screen, s.last_port);
    }
    if (s.recovery.back(now) && s.recovery.tries() > 0) say(screen, log::Level::notice, " is back after " + counted(uint64_t(s.recovery.tries()), "USB reset"));
    if (s.fault && s.fault->kind != Fault::Kind::unbound)
        clear_fault(s.fault, screen, "the screen reads again, so the USB reset that failed no longer matters");
}

void UsbCare::note_reading(size_t screen, const std::string& port, const PortReading& r, Nanos now) {
    Screen& s = screens_[screen];
    if (!is_watchable(s) || port_of(s)->path != port) return;
    if (r.state == PortState::unknown && r.why != s.port_why)
        say(screen, log::Level::warning, ": cannot tell whether anything is plugged into USB port " + port + " (" + r.why + ")");
    s.port_why = r.why;
    s.port = r.state;
    s.watching = true;
    switch (s.recovery.observe(now, r.state)) {
    case UsbRecovery::Step::reset:
        if (!due_) due_ = screen;
        break;
    case UsbRecovery::Step::give_up: say(screen, log::Level::warning, ": something is " + stuck_text(screen)); break;
    case UsbRecovery::Step::wait: break;
    }
}

UsbCare::Fault UsbCare::fault_of(const std::string& text, const std::string& hub, Nanos now) const {
    using Kind = Fault::Kind;
    return Fault{text, hub, !hub_present(hub, paths_) ? Kind::absent : hub_bound(hub, paths_) ? Kind::other : Kind::unbound, now};
}

void UsbCare::reset_ended(const Job& job, Nanos now) {
    const auto& [screen, ref] = job.ports[0];
    const ResetReport& r = job.report;
    const bool automatic = job.asked_by.empty();
    Screen& s = screens_[screen];
    if (r.outcome == ResetReport::Outcome::held) {
        s.held_by = joined(r.others);
        s.recovery.hold();
        return say(screen, log::Level::warning, ": something is " + stuck_text(screen));
    }
    if (r.outcome == ResetReport::Outcome::not_started) {
        // nothing was reset: not a try, and trying again every few seconds would only repeat the refusal
        s.fault = fault_of(r.error, ref.hub_interface, now);
        if (automatic) {
            s.held_by.clear();
            s.recovery.hold();
        }
        return say(screen, log::Level::err, ": " + r.error);
    }
    ++s.resets;
    // a reset of a hub resets every port on it: each screen watched there waits as if it had asked
    for (Screen& other : screens_) {
        auto at = port_of(other);
        if (&other != &s && !(other.watching && at && at->hub_interface == ref.hub_interface)) continue;
        if (automatic) other.recovery.reset_done(now);
        else other.recovery.manual_reset_done(now);
    }
    if (r.outcome == ResetReport::Outcome::failed) {
        s.fault = fault_of(r.error, ref.hub_interface, now);
        return say(screen, log::Level::err, ": " + r.error);
    }
    for (Screen& other : screens_) {
        if (other.fault && (&other == &s || other.fault->hub == ref.hub_interface)) forget_fault(other);
    }
    const std::string target = usb_target_text(ref), took = std::to_string(r.took / kMs) + " ms";
    const std::string also = r.others.empty() ? "nothing else was on it" : "it also dropped " + joined(r.others);
    const std::string waiting = "); waiting for the touchscreen to come back";
    if (automatic)
        say(screen, log::Level::warning,
            ": something is plugged into USB port " + ref.path + " but the kernel has not set it up; reset " + target + " in " + took + " (attempt " +
                std::to_string(s.recovery.attempts()) + " of " + std::to_string(kUsbResetsPerSpell) + ", " + also + waiting);
    else say(screen, log::Level::notice, ": " + target + " reset in " + took + " (" + also + waiting);
}

void UsbCare::finish_old_reset(Nanos now) {
    for (const std::string& hub : hubs_in_marker(marker_)) {
        if (hub_present(hub, paths_) && !hub_bound(hub, paths_)) begin_repair(hub, true, now);
        else unmark_hub(marker_, hub);
    }
}

void UsbCare::repair_ended(const Job& job, Nanos now) {
    if (!job.from_an_earlier_run) return;
    const std::string what = "the USB hub " + job.hub + " was left unbound by a reset cut short when touch-to-osc last stopped";
    if (job.repaired) return hooks_.say(kNoScreen, log::Level::warning, what + "; it is bound again");
    old_faults_.emplace_back(fault_of(what + ": " + job.repaired.error(), job.hub, now));
    hooks_.say(kNoScreen, log::Level::err, old_faults_.back()->text);
}

void UsbCare::look_at_fault(std::optional<Fault>& fault, size_t screen, Nanos now) {
    if (!fault || fault->kind == Fault::Kind::other) return;
    const std::string hub = fault->hub, name = "the USB hub " + hub;
    const bool present = hub_present(hub, paths_);
    if (fault->kind == Fault::Kind::absent) {
        if (present) clear_fault(fault, screen, name + " is back");
    } else if (hub_bound(hub, paths_)) {
        clear_fault(fault, screen, name + " is bound again");
        // which finds nothing to do but to take the marker away
        begin_repair(hub, false, now);
    } else if (!present) {
        clear_fault(fault, screen, name + " is gone (unplugged), so its failed reset no longer matters");
    } else if (jobs_.empty() && now - fault->tried_at >= sped_up(kRepairEvery)) {
        fault->tried_at = now;
        begin_repair(hub, false, now);
    }
}

void UsbCare::clear_fault(std::optional<Fault>& fault, size_t screen, const std::string& why) {
    if (screen == kNoScreen) {
        fault.reset();
        return hooks_.say(kNoScreen, log::Level::notice, why);
    }
    forget_fault(screens_[screen]);
    say(screen, log::Level::notice, ": " + why);
}

// a recovery held because a reset could not be started has that as its only reason: the two go together
void UsbCare::forget_fault(Screen& s) {
    s.fault.reset();
    if (s.recovery.held() && s.held_by.empty()) s.recovery.start_over();
}

std::vector<std::string> UsbCare::faults() const {
    std::vector<std::string> out;
    for (const auto& f : old_faults_) {
        if (f) out.push_back(f->text);
    }
    return out;
}

std::string UsbCare::stuck_text(size_t screen) const {
    const Screen& s = screens_[screen];
    const auto ref = port_of(s);
    const std::string head = "plugged into USB port " + (ref ? ref->path : std::string("?")) + " but the kernel has not set it up";
    const std::string send = "send " + prefix_ + "/device/" + s.config.id + "/usb_reset";
    if (s.recovery.held() && s.held_by.empty())
        return head + ", and touch-to-osc could not reset its USB connection by itself (the reasons say why): " + send + " resets it all the same";
    if (s.recovery.held())
        return head + "; touch-to-osc does not reset " + (ref ? usb_target_text(*ref) : std::string("its USB hub")) +
               " by itself, because that would also drop " + s.held_by + ": unplug the screen and plug it back in, give it a USB port of its own, or " + send +
               " to reset it anyway";
    if (s.recovery.gave_up())
        return head + ", and " + counted(uint64_t(s.recovery.tries()), "USB reset") +
               " did not bring it back, so touch-to-osc stopped resetting it: check the cable and its joints, then unplug the screen and plug it back in, or " +
               send + " to try again";
    return head + "; touch-to-osc resets the USB connection by itself (" + counted(s.resets, "reset") +
           " so far). If this keeps happening, check the cable and its joints";
}

std::string UsbCare::explain(size_t screen, const std::string& reader_says) const {
    const Screen& s = screens_[screen];
    if (s.seen.connected || !s.watching) return reader_says;
    switch (s.port) {
    case PortState::stuck: return stuck_text(screen);
    case PortState::empty: return reader_says + " (nothing is plugged into USB port " + watched_port(screen) + " now)";
    case PortState::setting_up: return reader_says + " (the kernel is setting up what is plugged into USB port " + watched_port(screen) + ")";
    default: return reader_says;
    }
}

}
