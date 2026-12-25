#include "control/report.h"

#include "config/setting.h"
#include "core/text.h"

#include "tto_version.h"

#include <algorithm>
#include <climits>
#include <cmath>

namespace tto {

namespace {

Args texts(const std::vector<std::string>& all) { return Args(all.begin(), all.end()); }

int32_t clamped(uint64_t n) { return int32_t(std::min<uint64_t>(n, INT32_MAX)); }

float seconds(Nanos t) { return float(std::round(double(t) / 1e8) / 10); }

float seconds_since(Nanos at, Nanos now) { return at ? seconds(now - at) : -1.0f; }

}

void Report::Health::add(const Health& h) {
    faults.insert(faults.end(), h.faults.begin(), h.faults.end());
    warnings.insert(warnings.end(), h.warnings.begin(), h.warnings.end());
}

Group Report::says_health(const std::string& under, const Health& h) const {
    Args reasons = texts(h.faults);
    reasons.insert(reasons.end(), h.warnings.begin(), h.warnings.end());
    return {says(under + "health", {h.level()}), says(under + "reasons", std::move(reasons))};
}

Report::Health Report::health_of(size_t i, Nanos now) {
    Health h;
    const DeviceConfig& d = device(i);
    const DevInfo& info = from_.screens.info(i);
    if (from_.screens.is_reopening(i) || info.state == DevState::restarting) {
        h.warnings.push_back(d.label + " is restarting after a settings change");
    } else if (!info.enabled) {
        if (from_.settings.as_listed(d.id).enabled) h.warnings.push_back(d.label + " is turned off by a saved setting");
    } else if (info.state == DevState::starting) {
        h.warnings.push_back(d.label + " is starting");
    } else if (info.state != DevState::ok) {
        h.faults.push_back(d.label + ": " + reason_of(i));
    }
    const int matching = from_.watch.last() ? from_.watch.last()->matching[i] : 0;
    if (info.connected && matching > 1 && d.match_port.empty())
        h.warnings.push_back(d.label + " matches " + std::to_string(matching) + " touchscreens (" + d.match_text() + ") and reads " +
                             (*info.port ? std::string("the one on port ") + info.port : "one of them") +
                             ", which can change when they are plugged in elsewhere: set match_port to choose");
    const Screens::Rates rates = from_.screens.rates(i);
    if (rates.resyncs)
        h.warnings.push_back(d.label + ": the kernel dropped touch events " + counted(rates.resyncs, "time") +
                             " in the last minute; the machine may be overloaded");
    if (rates.send_drops)
        h.warnings.push_back(d.label + ": " + counted(rates.send_drops, "touch message") +
                             " could not be sent in the last minute: the network or a receiver cannot keep up, or a receiver cannot be reached (" + prefix_ +
                             "/destinations lists them)");
    for (const auto& f : from_.usb.faults(i)) h.faults.push_back(f);
    if (from_.modes.calibrate_seconds(i, now))
        h.warnings.push_back(d.label + " is being calibrated: its touches are paused (" + prefix_ + "/device/" + d.id + "/calibrate 0 ends it)");
    return h;
}

Report::Health Report::health_beside_screens(Nanos now) const {
    Health h;
    h.faults = from_.usb.faults();
    for (const auto& f : from_.receivers.failures()) h.warnings.push_back("sending to " + f + "; check that it can be reached from this machine");
    if (from_.modes.identify_seconds(now)) h.warnings.push_back("touches are paused while screens are identified (" + prefix_ + "/identify 0 ends it)");
    for (const std::string& p : {run_.config_problem, from_.settings.load_problem(), from_.settings.store().problem(now), from_.state_file.problem(now)}) {
        if (!p.empty()) h.warnings.push_back(p);
    }
    return h;
}

std::string Report::state_of(size_t i) {
    const DevInfo& info = from_.screens.info(i);
    if (from_.screens.is_reopening(i)) return state_name(DevState::restarting);
    const ReadMode mode = from_.screens.mode(i);
    if (info.state != DevState::ok || !info.enabled || mode == ReadMode::touches) return state_name(info.state);
    return mode == ReadMode::identify ? "identifying" : "calibrating";
}

std::string Report::turned_off_by(const DeviceConfig& d) const {
    const std::string on = "send " + prefix_ + "/device/" + d.id + "/enabled 1 to turn it back on";
    if (!from_.settings.as_listed(d.id).enabled) return "turned off in the config file (enabled = false): set it to true there, or " + on;
    return "turned off by a saved setting (changed over OSC, for example from an app): turn it on there, or " + on;
}

std::string Report::reason_of(size_t i) {
    const DevInfo& info = from_.screens.info(i);
    if (from_.screens.is_reopening(i)) return "restarting after a settings change";
    if (!info.enabled) return turned_off_by(device(i));
    return info.connected ? std::string(info.reason) : from_.usb.explain(i, info.reason);
}

std::vector<StatusPart> Report::status(Nanos now) {
    std::vector<StatusPart> out;
    auto add = [&](const char* address, Args args) { out.push_back({{says(address, std::move(args))}, false}); };
    const Config& c = from_.settings.now();
    add("osc_api", {kOscApi});
    add("version", {std::string(TTO_VERSION)});
    add("run", {run_.number});
    std::vector<Health> screens;
    for (size_t i = 0; i < from_.screens.size(); ++i) screens.push_back(health_of(i, now));
    Health all;
    for (const auto& h : screens) all.add(h);
    all.add(health_beside_screens(now));
    out.push_back({says_health("", all), true});
    for (size_t i = 0; i < screens.size(); ++i) out.push_back({says_health("device/" + device(i).id + "/", screens[i]), true});
    add("host", {run_.host});
    add("config", {from_.settings.config_path()});
    add("settings_file", {from_.settings.file_in_use()});
    for (const auto& s : global_settings()) add(s.name, as_args(s.get(c)));
    Args allowed = c.osc.open_to_any ? Args{std::string("any")} : Args();
    allowed.insert(allowed.end(), c.osc.allowed_ips.begin(), c.osc.allowed_ips.end());
    add("allowed_ips", std::move(allowed));
    Args destinations;
    for (const auto& d : c.destinations) destinations.emplace_back(d.text());
    add("saved_destinations", std::move(destinations));
    add("overrides", texts(override_names(from_.settings.overrides())));
    Args ids;
    for (const auto& d : c.devices) ids.emplace_back(d.id);
    add("devices", std::move(ids));
    add("unused_screens", from_.watch.last() ? texts(from_.watch.last()->unused) : Args());
    add("identify_s", {int32_t(from_.modes.identify_seconds(now))});
    for (size_t i = 0; i < from_.screens.size(); ++i) add_screen(i, now, out);
    return out;
}

void Report::add_screen(size_t i, Nanos now, std::vector<StatusPart>& out) {
    const DeviceConfig& d = device(i);
    const DevInfo& info = from_.screens.info(i);
    const bool on = info.connected;
    auto add = [&](const std::string& name, Args args) { out.push_back({{says("device/" + d.id + "/" + name, std::move(args))}, false}); };
    for (const auto& s : device_settings()) {
        const std::string name = s.name;
        // what is in effect, not what was asked for
        if (name == "enabled") add(name, {int32_t(info.enabled ? 1 : 0)});
        else if (name == "aspect" && d.aspect == 0) add(name, {info.aspect});
        else add(name, as_args(s.get(d)));
    }
    add("connected", {int32_t(on ? 1 : 0)});
    add("state", {state_of(i)});
    add("reason", {reason_of(i)});
    add("calibrate_s", {int32_t(from_.modes.calibrate_seconds(i, now))});
    add("usb_watched_port", {from_.usb.watched_port(i)});
    add("usb_port_state", {std::string(from_.usb.port_state(i))});
    add("usb_resets", {clamped(from_.usb.resets(i))});
    add("name", {std::string(on ? info.name : "")});
    add("usb", {std::string(on ? info.usb : "")});
    add("port", {std::string(on ? info.port : "")});
    add("slots", {int32_t(on ? info.slots : 0)});
    add("size_mm", {on ? info.w_mm : 0.0f, on ? info.h_mm : 0.0f});
    add("grabbed", {int32_t(on && info.grabbed ? 1 : 0)});
}

std::vector<Group> Report::counters(Nanos now) {
    std::vector<Group> out;
    out.push_back({says("uptime_s", {clamped(uint64_t((now - run_.started) / kSec))})});
    for (size_t i = 0; i < from_.screens.size(); ++i) {
        const ReaderLink& l = from_.screens.link(i);
        const Screens::Rates rates = from_.screens.rates(i);
        const Nanos lost = l.last_loss_ns.load(), back = l.last_back_ns.load();
        auto add = [&](const char* name, Args args) { out.push_back({says("device/" + device(i).id + "/" + name, std::move(args))}); };
        add("contacts", {l.contacts.load()});
        add("oldest_s", {seconds_since(l.oldest_down_ns.load(), now)});
        add("last_event_s", {seconds_since(l.last_frame_ns.load(), now)});
        add("last_loss_s", {seconds_since(lost, now)});
        add("last_gone_s", {lost && back > lost ? seconds(back - lost) : -1.0f});
        add("rate_hz", {rates.rate_hz});
        add("latency_us", {rates.latency_us_p50, rates.latency_us_p99});
        add("counts", {int64_t(l.frames.load()), int64_t(l.touches.load()), int64_t(l.resyncs.load()), int64_t(l.send_drops.load()), int64_t(l.cancels.load()),
                       int64_t(l.losses.load())});
    }
    Args subscribers, destinations;
    for (const auto& l : from_.receivers.leases().all()) subscribers.emplace_back(l.to.text() + " " + std::to_string(l.seconds_left(now)));
    for (const auto& t : from_.receivers.all()) destinations.emplace_back(t.to.text() + (from_.receivers.is_failing(t.to) ? " failing" : " ok"));
    out.push_back({says("subscribers", std::move(subscribers))});
    out.push_back({says("destinations", std::move(destinations))});
    return out;
}

std::vector<Group> Report::alive(int32_t counter, int32_t status_number, Nanos now) {
    std::vector<Group> out(1);
    int32_t connected = 0, contacts = 0;
    Health h = health_beside_screens(now);
    for (size_t i = 0; i < from_.screens.size(); ++i) {
        h.add(health_of(i, now));
        connected += from_.screens.info(i).connected ? 1 : 0;
        const ActiveSnap& down = from_.screens.link(i).active.latest();
        contacts += down.n;
        Args args{down.frame};
        args.insert(args.end(), down.ids, down.ids + down.n);
        out.push_back({says("device/" + device(i).id + "/active", std::move(args))});
    }
    out[0] = {says("alive", {counter, run_.number, std::string(TTO_VERSION), h.level(), connected, int32_t(from_.screens.size()), contacts, status_number})};
    return out;
}

bool Report::has(const std::string& address) {
    if (addresses_.empty()) {
        const size_t skip = prefix_.size() + 1;
        const Nanos now = monotonic_ns();
        for (const auto& part : status(now)) {
            for (const auto& m : part.messages) addresses_.insert(m.address.substr(skip));
        }
        for (const auto& group : counters(now)) {
            for (const auto& m : group) addresses_.insert(m.address.substr(skip));
        }
    }
    return addresses_.count(address) > 0;
}

}
