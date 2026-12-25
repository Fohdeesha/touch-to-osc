#include "control/server.h"

#include "config/setting.h"
#include "core/file.h"
#include "core/log.h"
#include "core/process.h"
#include "core/text.h"
#include "input/touch_device.h"

#include "tto_version.h"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <poll.h>
#include <sys/random.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/timerfd.h>
#include <unistd.h>
#include <utility>

namespace tto {

namespace {

constexpr Nanos kTick = 100 * kMs;
constexpr Nanos kSettled = 300 * kMs;
constexpr Nanos kWholeStatusEvery = 10 * kSec;
constexpr Nanos kCancelsTake = kSec;
constexpr Nanos kKernelTakes = 30 * kSec;
constexpr Nanos kUsbCheckTakes = 2 * kSec;
constexpr Nanos kSavesTake = 3 * kSec;

UniqueFd ticks() {
    UniqueFd fd = needed(timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC), "a timer");
    itimerspec every{};
    every.it_interval.tv_nsec = every.it_value.tv_nsec = long(kTick);
    timerfd_settime(fd.get(), 0, &every, nullptr);
    return fd;
}

int32_t run_number() {
    int32_t n = 0;
    while (n == 0) {
        if (getrandom(&n, sizeof n, 0) != sizeof n) n = int32_t(uint32_t(realtime_ns()) | 1u);
    }
    return n;
}

std::string host_name() {
    char name[256] = {};
    return gethostname(name, sizeof name - 1) == 0 ? name : "";
}

}

Server::Server(Start start)
    : start_(std::move(start)),
      notify_(std::make_shared<const UniqueFd>(event_handle())),
      started_(monotonic_ns()),
      carried_(CarryOver::take(started_)),
      files_("files"),
      writer_(files_, waker(notify_)),
      settings_(start_.config, start_.saved, start_.config_path, writer_,
                [this](log::Level level, const std::string& text) { events_.say("settings-save", level, "settings", text); }),
      state_file_(
          start_.config.paths.state,
          {"keeping what touch-to-osc learns between runs in", "the USB port each screen was last on and the copy of the config that last worked are not kept",
           log::Level::warning},
          writer_, [this] { return std::optional<std::string>(state_text(state_)); },
          [this](log::Level level, const std::string& text) { events_.say("state-save", level, "settings", text); }),
      receivers_(settings_.now().destinations),
      events_(receivers_, settings_.now().osc.prefix + "/event"),
      screens_(settings_.now().devices, settings_.now().osc.prefix, notify_->get(), start_.paths),
      usb_(settings_.now().devices, settings_.now().osc.prefix, env_text("TTO_USB_ROOT"), usb_reset_marker(start_.config.paths.state),
           {[this](size_t screen, log::Level level, const std::string& text) {
                const std::string id = screen == UsbCare::kNoScreen ? std::string() : settings_.now().devices[screen].id;
                events_.say(id.empty() ? "usb" : id + "/usb", level, "usb", text, id);
            },
            [this](size_t screen, const std::string& port) {
                const std::string& id = settings_.now().devices[screen].id;
                if (port.empty()) state_.usb_ports.erase(id);
                else state_.usb_ports[id] = port;
                state_file_.changed(monotonic_ns());
            },
            waker(notify_)}),
      modes_(settings_, screens_, receivers_, events_),
      watch_(screens_.claims(), start_.paths, waker(notify_)),
      restarter_(start_.config_path, start_.exe, files_, waker(notify_)),
      report_({run_number(), started_, host_name(), start_.config_problem}, {settings_, screens_, usb_, modes_, receivers_, watch_, state_file_}),
      announcer_(report_, receivers_, screens_),
      commands_({settings_, receivers_, events_, screens_, usb_, modes_, watch_, restarter_, report_, announcer_}),
      timer_(ticks()),
      lost_events_seen_(screens_.size()) {
    restarter_.budget().set(carried_.restarts);
}

std::string Server::listen() {
    const Address at = settings_.now().osc.listen;
    UniqueFd fd(socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0));
    const sockaddr_in a = to_sockaddr(at);
    if (!fd || bind(fd.get(), reinterpret_cast<const sockaddr*>(&a), sizeof a) != 0) {
        const int e = errno;
        const std::string why = e == EADDRINUSE
                                    ? "another program listens there, most likely touch-to-osc itself (the service: systemctl stop touch-to-osc first); or "
                                : e == EADDRNOTAVAIL ? "that address is not one of this machine's; "
                                                     : "the port cannot be used; ";
        const std::string to_change = settings_.overrides().global.count("listen")
                                          ? "put it back: this address was set over OSC and is saved in " + settings_.store().path() +
                                                ", so delete its listen line (or the file) and start touch-to-osc again; osc.listen in " + start_.config_path +
                                                " applies then"
                                          : "change osc.listen in " + start_.config_path;
        return "cannot listen on UDP " + at.text() + " (" + errno_str(e) + "): " + why + to_change;
    }
    inbox_.emplace(std::move(fd), settings_, receivers_, commands_, settings_.now().osc.prefix);
    return {};
}

int Server::run() {
    const sigset_t set = stop_signals();
    pthread_sigmask(SIG_BLOCK, &set, nullptr);
    std::signal(SIGPIPE, SIG_IGN);
    signals_ = needed(signalfd(-1, &set, SFD_CLOEXEC | SFD_NONBLOCK), "a signal handle");
    count_libevdev_complaints();
    log::Level level = log::Level::info;
    if (log::parse_level(settings_.now().log.level.c_str(), level)) log::set_min_level(level);
    // the port first: a second copy started by hand must not touch the files of the one that runs
    if (const std::string problem = listen(); !problem.empty()) {
        TTO_CRIT("%s", problem.c_str());
        return 3;
    }
    begin();
    const bool good = loop();
    stop();
    return commands_.restarts() ? kRestartExit : good ? 0 : 4;
}

void Server::begin() {
    const Nanos now = monotonic_ns();
    const std::string& state = state_file_.path();
    int stale = 0;
    for (const std::string& f : {settings_.store().path(), state, usb_reset_marker(state)}) stale += remove_stale_temp_files(f);
    settings_.begin(now);
    say_what_runs();
    if (stale) TTO_NOTICE("removed %s that a stop or a power cut left in the middle of a save", counted(uint64_t(stale), "unfinished file").c_str());
    load_what_was_kept();
    usb_.finish_old_reset(now);
    take_over_leases(now);
    screens_.start();
    reading_since_ = monotonic_ns();
    sd_notify_msg("READY=1", true);
    watch_.start();
    keep_config_that_worked();
}

void Server::say_what_runs() const {
    const Config& c = settings_.now();
    TTO_NOTICE("touch-to-osc %s (osc_api %d), run %d, config %s", TTO_VERSION, kOscApi, report_.run().number, start_.config_path.c_str());
    TTO_NOTICE("OSC on UDP %s, prefix %s, commands and subscriptions from %s", c.osc.listen.text().c_str(), c.osc.prefix.c_str(),
               c.osc.open_to_any ? "ANY HOST" : joined(c.osc.allowed_ips).c_str());
    for (const auto& d : c.devices) {
        const char* off = d.enabled ? "" : settings_.as_listed(d.id).enabled ? ", turned off by a saved setting" : ", turned off in the config";
        TTO_NOTICE("device %s (%s): %s, rotation %d%s, silence %s%s", d.id.c_str(), d.label.c_str(), d.match_text().c_str(), d.rotation,
                   d.mirror.empty() ? "" : (", mirror " + d.mirror).c_str(), d.silence_ms ? (std::to_string(d.silence_ms) + " ms").c_str() : "off", off);
    }
    if (const std::string usb = env_text("TTO_USB_ROOT"); !usb.empty())
        TTO_WARN("USB recovery looks for USB under %s, not the machine's own, and waits a tenth as long between resets (TTO_USB_ROOT is set): that is for "
                 "tests only, unset it",
                 usb.c_str());
    if (c.destinations.empty()) TTO_NOTICE("no saved destinations: everything goes to subscribers");
    for (const auto& d : c.destinations)
        TTO_NOTICE("destination %s gets %s", d.address.text().c_str(),
                   d.touches && d.status ? "touches and status"
                   : d.touches           ? "touches (and the alive)"
                                         : "status (and the alive)");
    const std::string& file = settings_.store().path();
    if (file.empty()) TTO_NOTICE("settings changed over OSC are kept until a restart (paths.settings is empty)");
    else if (settings_.overrides().empty()) TTO_NOTICE("no saved settings; changes made over OSC are saved in %s", file.c_str());
    else TTO_NOTICE("saved settings from %s win over the config: %s", file.c_str(), joined(override_names(settings_.overrides())).c_str());
    for (const auto& n : settings_.notes()) TTO_WARN("%s", n.c_str());
    if (!settings_.load_problem().empty()) TTO_WARN("%s", settings_.load_problem().c_str());
    if (!start_.config_problem.empty()) TTO_WARN("%s", start_.config_problem.c_str());
    for (const auto& w : config_warnings(c)) TTO_WARN("%s", w.c_str());
}

void Server::load_what_was_kept() {
    std::string problem;
    state_ = load_state(state_file_.path(), &problem);
    if (!problem.empty()) TTO_WARN("%s", problem.c_str());
    const auto& devices = settings_.now().devices;
    for (auto it = state_.usb_ports.begin(); it != state_.usb_ports.end();) {
        const auto d = std::find_if(devices.begin(), devices.end(), [&](const DeviceConfig& x) { return x.id == it->first; });
        if (d == devices.end() || !parse_usb_port(it->second)) {
            it = state_.usb_ports.erase(it);
            state_file_.changed(monotonic_ns());
            continue;
        }
        usb_.set_last_port(size_t(d - devices.begin()), it->second);
        screens_.claims().was_on(size_t(d - devices.begin()), it->second);
        ++it;
    }
}

void Server::keep_config_that_worked() {
    if (!start_.config_problem.empty() || (state_.config_path == start_.config_path && state_.config_text == start_.config_text)) return;
    state_.config_path = start_.config_path;
    state_.config_text = start_.config_text;
    state_.config_saved = local_time_text();
    state_file_.changed(monotonic_ns());
}

void Server::take_over_leases(Nanos now) {
    for (const auto& l : carried_.leases) {
        if (!settings_.now().allows(l.to.ip)) {
            TTO_NOTICE("subscriber %s was not kept over the restart: it is no longer in osc.allowed_ips", l.to.text().c_str());
            continue;
        }
        receivers_.subscribe(l.to, l.seconds, now, l.wants);
        TTO_NOTICE("subscriber %s kept over the restart (%d s of its lease left)", l.to.text().c_str(), l.seconds);
    }
    if (carried_.request) inbox_->keep_answer(*carried_.request, now);
}

bool Server::has_begun(Nanos now) {
    if (announcer_.begun()) return true;
    if (!screens_.settled() && now - reading_since_ < kSettled) return false;
    announcer_.begin(now);
    next_second_ = now + kSec;
    whole_status_at_ = now;
    take_news(now);
    return true;
}

bool Server::loop() {
    while (!commands_.restarts()) {
        const int port = announcer_.begun() ? inbox_->fd() : -1;
        pollfd p[4] = {{port, POLLIN, 0}, {signals_.get(), POLLIN, 0}, {notify_->get(), POLLIN, 0}, {timer_.get(), POLLIN, 0}};
        if (poll(p, 4, -1) < 0) {
            if (errno == EINTR) continue;
            TTO_CRIT("waiting for events failed: %s", errno_str().c_str());
            return false;
        }
        if (p[1].revents) {
            signalfd_siginfo si{};
            const ssize_t got = read(signals_.get(), &si, sizeof si);
            TTO_NOTICE("stopping on %s", stop_signal_name(got == sizeof si ? int(si.ssi_signo) : SIGTERM));
            return true;
        }
        bool news = p[2].revents != 0;
        if (news) drain(notify_->get());
        if (p[3].revents) drain(timer_.get());
        const Nanos now = monotonic_ns();
        if (!has_begun(now)) continue;
        if (news) take_news(now);
        if (p[3].revents) tick(now);
        if (p[0].revents && inbox_->take_packets()) news = true;
        if (news) announcer_.send_status_changes(monotonic_ns());
    }
    return true;
}

void Server::take_news(Nanos now) {
    for (size_t i = 0; i < screens_.size(); ++i) take_screens_news(i, now);
    // a reset by itself can wait for a restart that is being prepared, which cannot wait for the reset
    usb_.collect(now, !restarter_.under_way());
    for (const auto& o : writer_.outcomes()) {
        if (o.path == settings_.store().path()) settings_.written(o, now);
        else if (o.path == state_file_.path()) state_file_.written(o, now);
    }
    take_unused_screens();
    if (const auto o = commands_.restart_checked(now)) inbox_->restart_checked(*o, now);
}

void Server::take_screens_news(size_t i, Nanos now) {
    ReaderLink& l = screens_.link(i);
    const std::string& id = settings_.now().devices[i].id;
    ModeTouch t;
    while (l.mode_touches.pop(t)) modes_.touched(i, t, now);
    ReaderEvent e;
    while (l.events.pop(e)) events_.say(id + "/" + event_kind_name(e.kind), log::Level(e.level), event_kind_name(e.kind), e.text, id);
    const uint64_t lost = l.lost_events.load(), more = lost - std::exchange(lost_events_seen_[i], lost);
    if (more)
        events_.say(id + "/lost", log::Level::warning, "device",
                    id + ": " + counted(more, "status event") + " about it were dropped because they came too fast (touches were not affected)", id);
}

void Server::take_unused_screens() {
    const bool first = !watch_.last();
    const std::vector<std::string> before = first ? std::vector<std::string>() : watch_.last()->unused;
    if (!watch_.take() || first) return;
    const std::vector<std::string>& now = watch_.last()->unused;
    for (const auto& s : now) {
        if (has(before, s)) continue;
        events_.say("screens", log::Level::notice, "screens",
                    "a touchscreen that no device reads was plugged in (port, usb id, name: " + s + "): to read it, send " + settings_.now().osc.prefix +
                        "/devices/add with an id, its usb id and its port, or add a [[device]] block (sudo touch-to-osc --list prints one)");
    }
    for (const auto& s : before) {
        if (!has(now, s)) events_.say("screens", log::Level::notice, "screens", "a touchscreen that no device read went away: " + s);
    }
}

void Server::tick(Nanos now) {
    if (modes_.expire(now)) announcer_.send_status_changes(now);
    // while a restart is being prepared the settings file is the restarter's
    if (!restarter_.under_way()) settings_.store().tick(now);
    state_file_.tick(now);
    if (const auto o = commands_.restart_checked(now)) inbox_->restart_checked(*o, now);
    if (now < next_second_) return;
    // one that was stopped for a while does not make up for the seconds it missed
    next_second_ = now - next_second_ > 2 * kSec ? now + kSec : next_second_ + kSec;
    every_second(now);
}

void Server::every_second(Nanos now) {
    if (const auto stuck = screens_.stalled(now)) end_on_stalled_screen(stuck->first, stuck->second);
    if (now - started_ >= kStartLasted) start_.guard.clear();
    const uint64_t complaints = libevdev_complaints();
    if (complaints != complaints_seen_ && complaints_log_.take(now)) {
        TTO_WARN("a touchscreen sent %llu events that its own description rules out (a fault in the screen or its driver); they were dropped or put right",
                 (unsigned long long)(complaints - complaints_seen_));
        complaints_seen_ = complaints;
    }
    commands_.expire_leases(now);
    inbox_->tick(now);
    screens_.sample(now);
    settings_.look_at_config_file(files_);
    std::vector<UsbCare::Seen> all;
    for (size_t i = 0; i < screens_.size(); ++i) {
        const DevInfo info = screens_.info(i);
        // one that is told to read another screen may still have the old one
        all.push_back({info.enabled, info.connected && !screens_.is_reopening(i), info.usb_port});
    }
    usb_.look(now, all);
    // these looks are a second apart, but for a few milliseconds
    const bool everything = now - whole_status_at_ >= kWholeStatusEvery - kSec / 2;
    if (everything) whole_status_at_ = now;
    announcer_.beat(now, everything);
    receivers_.report_failures(now, [&](const std::string& text) {
        TTO_WARN("sending to %s", text.c_str());
        events_.send("send", text, log::Level::warning, "");
    });
    events_.report_held_back(now);
    if (sd_watchdog_enabled()) sd_notify_msg("WATCHDOG=1");
}

void Server::end_on_stalled_screen(size_t i, Nanos since) {
    const std::string& id = settings_.now().devices[i].id;
    char stuck_for[32];
    std::snprintf(stuck_for, sizeof stuck_for, "%.1f s", double(since) / 1e9);
    const std::string text = id + ": the thread that reads it has not moved for " + stuck_for + " with " +
                             counted(uint64_t(screens_.link(i).contacts.load()), "contact") +
                             " down (an internal error); touch-to-osc stops so that its service starts it again, and every receiver drops what it holds";
    TTO_CRIT("%s", text.c_str());
    events_.send("device", text, log::Level::crit, id);
    // The readers that still answer cancel their contacts themselves, as at any stop; the stuck one cannot, and the bye covers its
    // contacts. Not a return through run(): that joins the readers, and this one is not coming back.
    screens_.stop(false, 300 * kMs);
    give_up_restart("touch-to-osc stops on an internal error");
    announcer_.bye();
    usb_.end();
    if (usb_.resetting()) wait_while_alive(kKernelTakes, false, [this](Nanos n) { return usb_.wait_idle(n); });
    settings_.store().flush();
    files_.wait_idle(kSavesTake);
    std::_Exit(4);
}

bool Server::wait_while_alive(Nanos max, bool extends_stop, const std::function<bool(Nanos)>& ends) {
    const Nanos until = monotonic_ns() + max;
    for (Nanos left = max; left > 0; left = until - monotonic_ns()) {
        if (ends(std::min(kSec, left))) return true;
        if (sd_watchdog_enabled()) sd_notify_msg("WATCHDOG=1");
        if (extends_stop) sd_notify_msg("EXTEND_TIMEOUT_USEC=5000000");
    }
    return false;
}

void Server::give_up_restart(const std::string& why) {
    const Nanos now = monotonic_ns();
    // its settings may be in the file by now: the ones in effect go back
    if (restarter_.give_up()) settings_.store().changed(now);
    inbox_->restart_checked({false, why}, now);
}

void Server::stop() {
    const bool restarts = commands_.restarts();
    const char* doing = restarts ? "restarting" : "stopping";
    sd_notify_msg(restarts ? "RELOADING=1" : "STOPPING=1");
    screens_.stop(restarts, kCancelsTake);
    watch_.stop();
    for (size_t i = 0; i < screens_.size(); ++i) take_screens_news(i, monotonic_ns());
    give_up_restart("touch-to-osc was stopped before it could restart");
    announcer_.bye();
    settings_.store().flush();
    usb_.end();
    // A reset cut short between its unbind and its bind leaves every device on that hub off, so one that is under way is waited for. And
    // exec cannot end a thread that the kernel holds, so a restart waits for a look at a port too.
    if (!wait_while_alive(usb_.resetting() || restarts ? kKernelTakes : kUsbCheckTakes, !restarts, [this](Nanos n) { return usb_.wait_idle(n); }))
        TTO_WARN("a USB %s is still waiting in the kernel; %s without waiting for it", usb_.resetting() ? "reset" : "port check", doing);
    usb_.collect(monotonic_ns(), false);
    state_file_.flush();
    if (!restarts && !files_.idle()) sd_notify_msg("EXTEND_TIMEOUT_USEC=5000000");
    if (!files_.wait_idle(kSavesTake)) TTO_WARN("a file is still being written (the disk is slow or stuck); %s without waiting for it", doing);
    for (const auto& o : writer_.outcomes()) {
        if (!o.result) TTO_ERR("writing %s failed (%s); %s without it", o.path.c_str(), o.result.error().c_str(), doing);
    }
    if (restarts) {
        CarryOver next;
        const Nanos now = monotonic_ns();
        for (const auto& l : receivers_.leases().all()) {
            if (const int left = l.seconds_left(now)) next.leases.push_back({l.to, left, l.wants});
        }
        next.restarts = restarter_.budget().left();
        next.request = inbox_->restart_request();
        next.put();
    }
    // Last, since a look at the input devices can wait for a USB device's lock for seconds: neither the contacts, the bye nor the files
    // may wait for that.
    if (!wait_while_alive(kKernelTakes, !restarts, [this](Nanos n) { return screens_.end_within(n) && watch_.ends_within(n); })) {
        TTO_ERR("a look at the input devices is still waiting in the kernel; touch-to-osc ends without it");
        std::_Exit(restarts ? 4 : 0);
    }
    TTO_NOTICE("%s", restarts ? "restarting" : "stopped");
}

}
