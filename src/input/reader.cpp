#include "input/reader.h"

#include "config/setting.h"
#include "core/process.h"
#include "core/text.h"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <exception>
#include <poll.h>

namespace tto {

namespace {

constexpr int kLookEveryMs = 2000;
constexpr int kForeignHoldMs = 2000;
constexpr int kHoldProbeMs = 5000;
constexpr int kHoldDoubtMs = 150;
constexpr int kAfterErrorMs = 500;
constexpr Nanos kFirstReports = 100 * kMs;

const char kDroppedOff[] = "the touchscreen dropped off USB: check its cable; it is read again as soon as it is back";

void copy_text(char* dst, size_t cap, const std::string& s) { std::snprintf(dst, cap, "%s", s.c_str()); }

std::string how_to_free(const std::string& node) { return "stop that program (fuser -v " + node + " names it)"; }

}

DeviceReader::DeviceReader(DeviceConfig cfg, size_t index, ReaderLink& link, ScreenClaims& claims, TouchOut& out, SysPaths paths)
    : cfg_(std::move(cfg)),
      index_(index),
      link_(link),
      claims_(claims),
      out_(out),
      paths_(std::move(paths)),
      folder_(paths_.dev_input),
      enabled_(cfg_.enabled) {
    link_.want_enabled.store(cfg_.enabled);
    link_.silence_ms.store(cfg_.silence_ms);
    info_.enabled = enabled_;
}

DeviceReader::~DeviceReader() {
    thread_.join();
    close_screen();
}

void DeviceReader::start() {
    thread_.start([this] { run(); });
}

void DeviceReader::event(EventKind kind, log::Level level, const std::string& text) {
    ReaderEvent e;
    e.kind = kind;
    e.level = uint8_t(level);
    copy_text(e.text, sizeof e.text, text);
    if (!link_.events.push(e)) link_.lost_events.fetch_add(1, std::memory_order_relaxed);
    notify();
}

void DeviceReader::event_with_count(EventKind kind, log::Level level, const std::string& text, int cancelled, const std::string& after) {
    event(kind, level, cfg_.id + text + "; " + counted(uint64_t(cancelled), "contact") + " cancelled" + after);
}

void DeviceReader::publish_info() {
    info_.enabled = enabled_;
    info_.state = enabled_ ? state_ : DevState::disabled;
    copy_text(info_.reason, sizeof info_.reason, enabled_ ? reason_ : "turned off");
    link_.info.back() = info_;
    link_.info.publish();
    notify();
}

void DeviceReader::set_state(DevState st, const std::string& reason) {
    if (st != state_ || reason != reason_) publish_state(st, reason);
}

void DeviceReader::publish_state(DevState st, const std::string& reason) {
    state_ = st;
    reason_ = reason;
    publish_info();
}

// for a screen that is gone: said before it is closed, which can take the kernel a while
void DeviceReader::publish_gone(DevState st, const std::string& reason) {
    info_.connected = info_.grabbed = false;
    publish_state(st, reason);
}

void DeviceReader::run() {
    set_thread_name(("touch-" + cfg_.id).c_str());
    publish_info();
    while (!link_.stop.load()) {
        try {
            if (open_screen()) session();
            else wait_for_change(kLookEveryMs);
        } catch (const std::exception& e) {
            recover(e.what());
        }
    }
    close_screen();
    publish_info();
}

void DeviceReader::recover(const char* what) {
    int n = cancel("device lost");
    close_screen();
    try {
        event_with_count(EventKind::device, log::Level::err, std::string(": reading stopped on an internal error (") + what + ")", n,
                         "; trying again in a second");
        set_state(DevState::read_error, std::string("internal error while reading (") + what + "); touch-to-osc tries again every second");
    } catch (const std::exception&) {
        // out of memory, most likely: the contacts are cancelled, and that is what counts
    }
    wait_for_change(1000);
}

void DeviceReader::wait_for_change(int timeout_ms) {
    pollfd p[2] = {{folder_.fd(), POLLIN, 0}, {link_.wake.get(), POLLIN, 0}};
    poll(p, 2, timeout_ms);
    folder_.look_again();
    if (!p[1].revents) return;
    drain(link_.wake.get());
    if (link_.cfg_gen.load() != cfg_gen_) {
        pull_config();
        publish_info();
    }
    apply_enabled();
    apply_mode();
}

void DeviceReader::pull_config() {
    const DeviceConfig before = cfg_;
    {
        std::lock_guard<std::mutex> lock(link_.cfg_mutex);
        cfg_ = link_.next_cfg;
        cfg_gen_ = link_.cfg_gen.load();
    }
    if (differ(before, cfg_, Effect::reopens)) was_read_ = false;
    info_.cfg_gen = cfg_gen_;
}

bool DeviceReader::open_screen() {
    const auto nodes = scan_nodes(paths_);
    const NodeInfo* n = claims_.pick(index_, nodes);
    if (!n) {
        refused_since_ = 0;
        say_nothing_matches(nodes);
        return false;
    }
    if (int e = device_.open(*n)) {
        say_cannot_open(*n, e);
        return false;
    }
    refused_since_ = 0;
    if (!claims_.claim(index_, *n)) {
        device_.close();
        return false;
    }
    node_ = n->node;
    copy_text(info_.name, sizeof info_.name, printable(n->name));
    copy_text(info_.usb, sizeof info_.usb, usb_identity(*n));
    copy_text(info_.port, sizeof info_.port, n->port());
    copy_text(info_.usb_port, sizeof info_.usb_port, n->usb_port);
    return true;
}

void DeviceReader::say_nothing_matches(const std::vector<NodeInfo>& nodes) {
    const std::string match = cfg_.match_text();
    DeviceConfig on_any_port = cfg_;
    on_any_port.match_port.clear();
    const bool names_more = cfg_.match_usb || !cfg_.match_serial.empty();
    const NodeInfo *moved = nullptr, *other = nullptr;
    bool taken = false;
    std::string why;
    for (const auto& n : nodes) {
        if (matches(cfg_, n)) {
            if (n.is_touchscreen()) taken = true;
            else if (!other) other = &n;
        } else if (names_more && matches(on_any_port, n) && n.is_touchscreen() && !claims_.claimed(n.sysname)) {
            moved = &n;
        }
    }
    if (taken) {
        set_state(DevState::not_connected,
                  "every touchscreen matching " + match + " is read by another device in the config: set match_port to tell them apart");
    } else if (other) {
        other->kind(&why);
        set_state(DevState::not_touchscreen, match + " is \"" + printable(other->name) + "\" (" + other->node + "), and " + why +
                                                 ": check match_usb and match_port against touch-to-osc --list");
    } else if (moved) {
        set_state(DevState::not_connected, "a " + moved->id.text() + " touchscreen is plugged into port " + moved->port() + ", not " + cfg_.match_port +
                                               ": plug it into " + cfg_.match_port + ", or set match_port to " + moved->port());
    } else if (was_read_) {
        set_state(DevState::not_connected, kDroppedOff);
    } else {
        set_state(DevState::not_connected, "no input device matches " + match + ": plug the touchscreen in, or check the id with touch-to-osc --list");
    }
}

void DeviceReader::say_cannot_open(const NodeInfo& n, int error) {
    switch (error) {
    case EACCES:
    case EPERM:
        // a new node is root-only until udev applies its group a moment later: only a refusal that lasts is a fault
        if (!refused_since_) refused_since_ = monotonic_ns();
        if (monotonic_ns() - refused_since_ >= kSec)
            set_state(DevState::no_permission, "cannot open " + n.node + ": permission denied; run touch-to-osc as root or as a member of the input group");
        return;
    case ENOENT:
    case ENODEV:
    case ENXIO: set_state(DevState::not_connected, n.node + " went away while opening it: check the touchscreen's USB cable"); break;
    case ESTALE: set_state(DevState::read_error, n.node + " is not the touchscreen that was found there a moment ago; looking again"); break;
    default: set_state(DevState::read_error, "cannot open " + n.node + ": " + errno_str(error) + "; unplug and replug the touchscreen"); break;
    }
    refused_since_ = 0;
}

void DeviceReader::close_screen() {
    // first, since a stop waits for this, and closing the screen can take the kernel a while
    link_.sends.store(false);
    info_.connected = info_.grabbed = false;
    device_.close();
    claims_.release(index_);
}

void DeviceReader::session() {
    begin_session();
    while (turn()) {
    }
}

// A USB touchscreen is asked for reports only while somebody has it open, and one that was just plugged in starts with nothing on it:
// a finger that was there all along shows up in the first reports, and looks like one that comes down then.
void DeviceReader::hear_first_reports() {
    const Nanos until = monotonic_ns() + kFirstReports;
    for (Nanos left = kFirstReports; left > 0 && !link_.stop.load(); left = until - monotonic_ns()) {
        pollfd p{device_.fd(), POLLIN, 0};
        if (poll(&p, 1, int(left / kMs) + 1) <= 0) continue;
        for (Nanos at = 0;;) {
            const TouchDevice::Event e = device_.next(at);
            if (e == TouchDevice::Event::none) break;
            if (e == TouchDevice::Event::lost) return;
        }
    }
}

void DeviceReader::begin_session() {
    const int refused = device_.grab();
    const bool foreign = refused == EBUSY;
    if (refused == 0 && !cfg_.grab) device_.let_go();
    hear_first_reports();
    link_.sends.store(true);
    mapping_ = Mapping(cfg_, device_.x(), device_.y());
    tracker_.reset(device_.read_slots());
    touched_ = device_.read(tracker_);
    tracker_.mute_down_slots();
    enabled_ = link_.want_enabled.load();
    mode_ = link_.mode.load();
    session_began_ = last_frame_ = monotonic_ns();
    frame_before_ = 0;
    went_quiet_ = hold_doubt_ = false;
    was_read_ = true;
    info_.connected = true;
    info_.grabbed = refused == 0 && cfg_.grab;
    info_.slots = device_.read_slots();
    info_.w_mm = mapping_.width_mm();
    info_.h_mm = mapping_.height_mm();
    info_.aspect = mapping_.aspect();
    publish_active();
    std::string held;
    if (foreign) {
        held = ", but another program holds it";
        publish_state(DevState::grab_refused, "another program holds " + node_ + " exclusively, so no touches reach touch-to-osc: " + how_to_free(node_));
    } else {
        if (!cfg_.grab) held = ", not grabbed (grab = false)";
        else if (refused) held = ", and it cannot be held exclusively (" + errno_str(refused) + ")";
        publish_state(DevState::ok, "");
    }
    std::string gone;
    const Nanos lost_at = link_.last_loss_ns.load(std::memory_order_relaxed);
    if (lost_at > link_.last_back_ns.load(std::memory_order_relaxed)) {
        link_.last_back_ns.store(session_began_, std::memory_order_relaxed);
        char took[48];
        std::snprintf(took, sizeof took, ", back after %.1f s", double(session_began_ - lost_at) / 1e9);
        gone = took;
    }
    const std::string port = info_.port;
    event(EventKind::device, log::Level::notice,
          cfg_.id + " connected: " + info_.name + " (usb " + info_.usb + ")" + (port.empty() ? "" : " on port " + port) + ", " + node_ + held + gone);
    if (cfg_.aspect == 0 && mapping_.width_mm() == 0 && !hinted_aspect_) {
        hinted_aspect_ = true;
        char aspect[16];
        std::snprintf(aspect, sizeof aspect, "%.2f", double(mapping_.aspect()));
        event(EventKind::device, log::Level::notice,
              cfg_.id + " reports no physical size, so its aspect " + aspect +
                  " (width / height) is worked out from its units and may be wrong: set aspect for it (1.778 for a 16:9 display)");
    }
}

int DeviceReader::wait_ms() const {
    int ms = INT_MAX;
    const int32_t silence = link_.silence_ms.load(std::memory_order_relaxed);
    if (enabled_ && mode_ == ReadMode::touches && silence > 0 && tracker_.announced() > 0)
        ms = int(std::max<Nanos>(0, (last_frame_ + Nanos(silence) * kMs - monotonic_ns() + kMs - 1) / kMs));
    if (state_ == DevState::grab_refused) ms = std::min(ms, kForeignHoldMs);
    // without the grab another program can take the screen for itself at any time, and nothing tells this reader
    else if (unheld()) ms = std::min(ms, hold_doubt_ ? kHoldDoubtMs : kHoldProbeMs);
    return ms == INT_MAX ? -1 : ms;
}

bool DeviceReader::turn() {
    pollfd p[2] = {{device_.fd(), POLLIN, 0}, {link_.wake.get(), POLLIN, 0}};
    const int r = poll(p, 2, wait_ms());
    if (r < 0 && errno != EINTR) {
        lost(errno);
        return false;
    }
    const bool input = r > 0 && p[0].revents, timed_out = r == 0;
    if (r > 0 && p[1].revents && !take_orders()) return false;
    if (state_ == DevState::grab_refused) return wait_out_foreign_hold(input, timed_out);
    // also when the wait ran out: what came in that moment tells a silent screen from one that is not
    if ((input || timed_out) && !read_frames()) return false;
    end_if_silent();
    look_for_foreign_hold(input, timed_out);
    return true;
}

bool DeviceReader::take_orders() {
    drain(link_.wake.get());
    if (link_.stop.load()) {
        const char* why = link_.restarting.load() ? "restarting" : "stopping";
        if (int n = cancel(why)) event_with_count(EventKind::device, log::Level::notice, std::string(": ") + why, n);
        close_screen();
        return false;
    }
    if (link_.cfg_gen.load() != cfg_gen_) {
        const DeviceConfig before = cfg_;
        pull_config();
        if (differ(before, cfg_, Effect::reopens)) {
            int n = cancel("reconfigured");
            event_with_count(EventKind::device, log::Level::notice, ": restarting after a settings change", n);
            close_screen();
            apply_enabled();
            apply_mode();
            publish_state(DevState::restarting, "restarting after a settings change");
            return false;
        }
        if (differ(before, cfg_, Effect::remaps)) {
            int n = cancel("reconfigured");
            event_with_count(EventKind::device, log::Level::notice, ": touch positions map differently after a settings change", n);
        }
        mapping_ = Mapping(cfg_, device_.x(), device_.y());
        info_.aspect = mapping_.aspect();
        publish_info();
    }
    apply_enabled();
    apply_mode();
    return true;
}

bool DeviceReader::read_frames() {
    for (;;) {
        Nanos at = 0;
        switch (device_.next(at)) {
        case TouchDevice::Event::frame: on_frame(at); break;
        case TouchDevice::Event::resync: on_resync(); break;
        case TouchDevice::Event::released: on_released(); break;
        case TouchDevice::Event::none: return true;
        case TouchDevice::Event::lost: lost(device_.error()); return false;
        }
    }
}

void DeviceReader::on_frame(Nanos at) {
    link_.frames.fetch_add(1, std::memory_order_relaxed);
    if (touched_ && frame_before_ && at > frame_before_) {
        link_.touched_frames.fetch_add(1, std::memory_order_relaxed);
        link_.touched_ns.fetch_add(at - frame_before_, std::memory_order_relaxed);
    }
    frame_before_ = last_frame_ = at;
    link_.last_frame_ns.store(at, std::memory_order_relaxed);
    touched_ = device_.read(tracker_);
    if (went_quiet_) {
        went_quiet_ = false;
        bool same = false;
        for (int s = 0; s < tracker_.slots(); ++s) same = same || (tracker_.raw(s).tracking != -1 && tracker_.raw(s).tracking == quiet_tracking_[s]);
        if (same && !hinted_quiet_) {
            hinted_quiet_ = true;
            event(EventKind::silence, log::Level::warning,
                  cfg_.id +
                      " went quiet with a finger down (silence_ms ended it), then reported the same finger again without letting go: if this screen reports " +
                      "only while a finger moves, set silence_ms = 0 for it; if it reports all the time, check its USB cable");
        }
    }
    if (!enabled_) return;
    const int n = tracker_.end_frame(events_, at);
    if (mode_ != ReadMode::touches) report_paused(n);
    else if (n) send(n, at);
    else if (touched_) out_.still(at);
}

void DeviceReader::on_resync() {
    touched_ = device_.read(tracker_);
    link_.resyncs.fetch_add(1, std::memory_order_relaxed);
    if (!enabled_) return;
    int n = cancel("resync");
    event_with_count(EventKind::resync, log::Level::warning, ": the kernel dropped touch events because they were not read in time; state read again", n,
                     ". If this repeats, the machine is overloaded");
}

void DeviceReader::on_released() {
    touched_ = device_.read(tracker_);
    if (!enabled_) return;
    int n = cancel("device lost");
    event_with_count(EventKind::device, log::Level::warning, ": the kernel released the touchscreen (it is going away or was reset)", n);
}

void DeviceReader::end_if_silent() {
    const int32_t silence = link_.silence_ms.load(std::memory_order_relaxed);
    const Nanos quiet = monotonic_ns() - last_frame_;
    if (!enabled_ || mode_ != ReadMode::touches || silence <= 0 || tracker_.announced() == 0 || quiet < Nanos(silence) * kMs) return;
    for (int s = 0; s < tracker_.slots(); ++s) quiet_tracking_[s] = tracker_.raw(s).tracking;
    went_quiet_ = true;
    int n = cancel("device silent");
    event_with_count(EventKind::silence, log::Level::warning, " sent nothing for " + std::to_string(quiet / kMs) + " ms with contacts down", n,
                     ". If this repeats, check the touchscreen's USB cable");
    if (unheld() && device_.try_grab() == EBUSY) foreign_hold();
}

void DeviceReader::look_for_foreign_hold(bool input, bool timed_out) {
    if (input) hold_doubt_ = false;
    const bool silence_would_tell = tracker_.announced() > 0 && link_.silence_ms.load(std::memory_order_relaxed) > 0;
    if (!timed_out || !unheld() || silence_would_tell) return;
    // one refusal can be another reader's own check of the same kind landing on this one: only a second, a moment later, is a hold
    const bool refused = device_.try_grab() == EBUSY;
    if (refused && hold_doubt_) foreign_hold();
    hold_doubt_ = refused && !hold_doubt_;
}

void DeviceReader::foreign_hold() {
    int n = cancel("device lost");
    event_with_count(EventKind::grab, log::Level::warning, ": another program took " + node_ + " for itself", n,
                     ", and no touches reach touch-to-osc until it lets go");
    set_state(DevState::grab_refused, "another program took " + node_ + " exclusively, so no touches reach touch-to-osc: " + how_to_free(node_));
}

bool DeviceReader::wait_out_foreign_hold(bool input, bool timed_out) {
    // events reach this reader only once the other program has let go, and libevdev missed what it took meanwhile (the current
    // slot among it): the screen is read again from scratch, never from them
    if (int e = input ? device_.discard() : 0) {
        lost(e);
        return false;
    }
    if ((!input && !timed_out) || device_.try_grab() != 0) return true;
    event(EventKind::grab, log::Level::notice, cfg_.id + ": the other program let go of " + node_ + "; reading it afresh");
    cancel("device lost");
    close_screen();
    return false;
}

void DeviceReader::lost(int error) {
    int n = cancel("device lost");
    link_.losses.fetch_add(1, std::memory_order_relaxed);
    link_.last_loss_ns.store(monotonic_ns(), std::memory_order_relaxed);
    if (error == ENODEV) {
        event_with_count(EventKind::device, log::Level::warning, " lost: unplugged or dropped off USB", n);
        publish_gone(DevState::not_connected, kDroppedOff);
    } else {
        event_with_count(EventKind::device, log::Level::err, " lost: reading " + node_ + " failed (" + errno_str(error) + ")", n);
        publish_gone(DevState::read_error, "reading " + node_ + " failed: " + errno_str(error) + "; unplug and replug the touchscreen");
    }
    close_screen();
    // one that opens and fails at once must not be tried as fast as that goes
    if (error != ENODEV || monotonic_ns() - session_began_ < Nanos(kAfterErrorMs) * kMs) wait_for_change(kAfterErrorMs);
}

int DeviceReader::cancel(const char* reason) {
    const int n = tracker_.cancel_all(reason, events_);
    if (mode_ != ReadMode::touches) {
        report_paused(n);
        return 0;
    }
    if (n) send(n, 0);
    return n;
}

void DeviceReader::send(int n, Nanos at) {
    frame_ = frame_ == INT32_MAX ? 1 : frame_ + 1;
    auto count = [&](Phase p) { return uint64_t(std::count_if(events_, events_ + n, [p](const TouchEvent& e) { return e.phase == p; })); };
    link_.touches.fetch_add(count(Phase::down), std::memory_order_relaxed);
    link_.cancels.fetch_add(count(Phase::cancel), std::memory_order_relaxed);
    out_.send(events_, n, mapping_, frame_, at);
    publish_active();
}

void DeviceReader::report_paused(int n) {
    bool any = false;
    for (const TouchEvent* e = events_; e != events_ + n; ++e) {
        if (e->phase == Phase::move) continue;
        any = true;
        ModeTouch m;
        m.contact = e->contact;
        m.down = e->phase == Phase::down;
        mapping_.map(e->x, e->y, m.x, m.y);
        mapping_.map_uncalibrated(e->x, e->y, m.u, m.v);
        link_.mode_touches.push(m);
    }
    if (any) notify();
}

void DeviceReader::publish_active() {
    ActiveSnap& s = link_.active.back();
    s.frame = frame_;
    s.n = tracker_.active_ids(s.ids);
    link_.contacts.store(s.n, std::memory_order_relaxed);
    link_.oldest_down_ns.store(tracker_.oldest_down(), std::memory_order_relaxed);
    link_.active.publish();
}

void DeviceReader::apply_enabled() {
    const bool want = link_.want_enabled.load();
    if (want == enabled_) return;
    if (!want) {
        int n = cancel("device disabled");
        event_with_count(EventKind::enabled, log::Level::notice, " turned off", n);
    } else {
        if (device_.is_open()) {
            touched_ = device_.read(tracker_);
            tracker_.mute_down_slots();
        }
        event(EventKind::enabled, log::Level::notice, cfg_.id + " turned back on");
    }
    enabled_ = want;
    publish_info();
}

// on the way in the contacts receivers know of are cancelled; on the way out, too, a finger that is down stays muted until it lifts
void DeviceReader::apply_mode() {
    const ReadMode want = link_.mode.load();
    if (want == mode_) return;
    cancel(want == ReadMode::identify ? "identifying" : "calibrating");
    mode_ = want;
}

}
