#include "control/commands.h"

#include "control/describe.h"
#include "control/packets.h"
#include "core/log.h"
#include "core/names.h"
#include "core/text.h"

#include "tto_version.h"

#include <algorithm>
#include <cstdio>
#include <utility>

namespace tto {

namespace {

using Outcome = Commands::Outcome;

constexpr int kMaxLeaseSeconds = 60;
constexpr int kUsualLeaseSeconds = 10;

Outcome refused(std::string why) { return {false, std::move(why)}; }

Outcome outcome_of(const Status& s) { return s ? Outcome() : refused(s.error()); }

template <typename List, typename T>
void drop(List& list, const T& item) {
    list.erase(std::remove(list.begin(), list.end(), item), list.end());
}

// Buttons of many apps always send a number, 1 when they are pressed and 0 when they are let go, so those two are no port.
Result<Address> answer_to(const char* command, const Commands::Call& c) {
    if (c.args.empty()) return c.from;
    const int64_t port = c.args.size() == 1 ? whole_number(c.args[0]).value_or(-1) : -1;
    if (port == 0 || port == 1) return c.from;
    if (port < 0 || port > 65535) return err(std::string(command) + " takes nothing, or the port to answer to (2-65535)");
    return Address{c.from.ip, uint16_t(port)};
}

std::optional<int> mode_seconds(const Args& args) {
    const auto s = args.size() == 1 ? whole_number(args[0]) : std::nullopt;
    return s && *s >= 0 && *s <= kMaxModeSeconds ? std::optional<int>(int(*s)) : std::nullopt;
}

std::string read_wants(const std::string& words, Wants& out) {
    bool chosen = false;
    for (const std::string& w : split(words, ' ')) {
        if (w.empty()) continue;
        if (w == "plain") {
            out.plain = true;
            continue;
        }
        if (w != "all" && w != "touches" && w != "status")
            return "subscribe: " + (text_problem(w, 32).empty() ? quoted(w) : std::string("that word")) + " is not one of all, touches, status, plain";
        if (chosen) return "subscribe takes one of all, touches and status";
        chosen = true;
        out.touches = w != "status";
        out.status = w != "touches";
    }
    return {};
}

std::string outdated_calibrations(const Config& before, const Config& after, const std::string& prefix) {
    std::string out;
    for (const auto& d : after.devices) {
        const DeviceConfig* was = before.device(d.id);
        if (!was || d.calibration.empty() || d.calibration != was->calibration || (d.rotation == was->rotation && d.mirror == was->mirror)) continue;
        out += (out.empty() ? "" : "; ") +
               ("the calibration of " + d.id + " was made for its old rotation and mirror and does not fit these: calibrate it again, or send " + prefix +
                "/device/" + d.id + "/calibration with nothing to remove it");
    }
    return out;
}

std::string with_note(const std::string& text, const std::string& note) { return note.empty() ? text : text + "; " + note; }

}

// clang-format off
const std::vector<Commands::Command>& Commands::table() {
    using C = Commands;
    auto always = [](const char* text) { return [text](const Commands&, size_t) { return std::string(text); }; };
    static const std::vector<Command> table = {
        {"device/*/usb_reset", &C::usb_reset, false, "Reset USB", {}, [](const Commands& c, size_t screen) { return c.use_.usb.reset_drops(screen); },
         "Resets the USB hub the screen's port belongs to now."},
        {"device/*/calibrate", &C::calibrate, false, "Guided calibration", {{"seconds", "int", "[0,60]"}}, nullptr,
         "Pauses this screen's touches and reports each touch before calibration, for an app that shows targets; 0 ends it."},
        {"device/*/calibration/fit", &C::fit_calibration, false, "Fit calibration", {{"points", "floats", "[12,64]"}}, nullptr,
         "Fits and saves the calibration from x y u v points: where each target was shown and where it was touched."},
        {"allowed_ips/add", &C::allow_host, false, "Allow a host", {{"ip", "text"}}, nullptr, "Lets a host subscribe and send commands."},
        {"allowed_ips/remove", &C::remove_host, false, "Remove a host", {{"ip", "text"}}, nullptr, "Stops a host from subscribing and sending commands."},
        {"saved_destinations/add", &C::add_destination, false, "Add a destination",
         {{"address", "text"}, {"touches", "flag"}, {"status", "flag"}, {"plain", "flag"}}, nullptr, "Sends everything to IP:PORT without a subscription."},
        {"saved_destinations/remove", &C::remove_destination, false, "Remove a destination", {{"address", "text"}}, nullptr, "Stops sending to IP:PORT."},
        {"devices/add", &C::add_device, false, "Add a screen", {{"id", "text"}, {"match_usb", "text"}, {"match_port", "text"}},
         always("touch-to-osc restarts to add it: every contact is cancelled."), "Adds a device for a touchscreen; unused_screens lists the ones no device reads."},
        {"devices/remove", &C::remove_device, false, "Remove a screen", {{"id", "text"}},
         always("touch-to-osc restarts to remove it: every contact is cancelled."), "Removes a device, and the settings saved for it."},
        {"identify", &C::identify, false, "Identify screens", {{"seconds", "int", "[0,60]"}}, nullptr,
         "Pauses every screen's touches and reports which screen each touch lands on; 0 ends it."},
        {"settings/forget", &C::forget_setting, false, "Forget saved settings", {{"name", "text"}}, always("Settings changed here go back to the config file's values."),
         "Forgets one saved setting by its name in overrides, device/<id> for all of one device's, or all of them with no name."},
        {"restart", &C::restart, false, "Restart", {},
         always("Every contact is cancelled and touch-to-osc starts again; touches stop for about a second."),
         "Starts touch-to-osc again from its config file and saved settings."},
        {"subscribe", &C::subscribe, true},
        {"unsubscribe", &C::unsubscribe, true},
        {"hello", &C::hello, true},
        {"ping", &C::ping, true},
        {"status/send", &C::send_status, true},
        {"describe", &C::describe, true},
    };
    return table;
}
// clang-format on

namespace {

const Commands::Command* find_command(const std::vector<std::string>& parts) {
    const auto& table = Commands::table();
    auto c = std::find_if(table.begin(), table.end(), [&](const Commands::Command& x) { return fits(parts, x.address); });
    return c == table.end() ? nullptr : &*c;
}

}

bool Commands::only_asks(const std::string& at) const {
    if (!starts_with(at, prefix_ + "/")) return false;
    const Command* c = find_command(split(at.substr(prefix_.size() + 1), '/'));
    return c && c->only_asks;
}

Outcome Commands::run(const osc::Message& m, const Address& from, Nanos now) {
    if (!starts_with(m.address, prefix_ + "/")) return refused("unknown address: every address here starts with " + prefix_ + "/");
    const auto parts = split(m.address.substr(prefix_.size() + 1), '/');
    const Command* command = find_command(parts);
    if ((pending_ || restarts_) && !(command && command->only_asks)) return refused("touch-to-osc is restarting: send it again in a moment");
    Call c{m.args, from, 0, now};
    const auto& devices = config().devices;
    if (parts[0] == "device" && parts.size() > 2) {
        while (c.screen < devices.size() && devices[c.screen].id != parts[1]) ++c.screen;
        if (c.screen == devices.size()) return refused("no device " + parts[1] + " (devices: " + config().device_ids() + ")");
    }
    if (command) return (this->*command->run)(c);
    if (parts[0] == "device" && parts.size() == 3) return set_device(parts[2], c);
    const GlobalSetting* s = parts.size() == 1 ? find_setting(global_settings(), parts[0]) : nullptr;
    return s ? set_global(*s, c) : unknown(parts);
}

Outcome Commands::unknown(const std::vector<std::string>& parts) const {
    const std::string name = joined(parts, "/");
    if (name == "allowed_ips" || name == "saved_destinations")
        return refused(name + " is changed with " + address(name + "/add") + " and " + address(name + "/remove"));
    if (is_only_sent(name) || use_.report.has(name)) return refused(name + " is reported by touch-to-osc and cannot be set");
    std::vector<std::string> known{"request"};
    for (const auto& c : table()) {
        if (!starts_with(c.address, "device/")) known.push_back(c.address);
    }
    for (const auto& s : global_settings()) known.push_back(s.name);
    const std::string near = closest_name(name, known);
    return refused("unknown address" + (near.empty() ? "" : " (did you mean " + address(near) + "?)"));
}

osc::Message Commands::here(bool allowed) const {
    return {address("here"),
            {use_.report.run().host, std::string(TTO_VERSION), kOscApi, int32_t(config().osc.listen.port), int32_t(config().devices.size()),
             int32_t(allowed ? 1 : 0)}};
}

Outcome Commands::hello(const Call& c) {
    const auto to = answer_to("hello", c);
    if (!to) return refused(to.error());
    use_.receivers.answer(*to, here(true));
    return {};
}

Outcome Commands::ping(const Call& c) {
    const auto to = answer_to("ping", c);
    if (!to) return refused(to.error());
    use_.receivers.answer(*to, {address("pong"), {use_.report.run().number}});
    return {};
}

Outcome Commands::send_status(const Call& c) {
    const auto to = answer_to("status/send", c);
    if (!to) return refused(to.error());
    if (!status_requests_.take(c.from.ip, c.now)) return refused("at most 5 status requests a second");
    use_.announcer.send_status_to(*to, c.now);
    return {};
}

Outcome Commands::describe(const Call& c) {
    const auto to = answer_to("describe", c);
    if (!to) return refused(to.error());
    if (!descriptions_.take(c.from.ip, c.now)) return refused("at most 2 descriptions a second");
    std::vector<Group> all;
    for (const auto& item : describe_items(use_.settings, *this)) all.push_back({{address("describe/item"), {item}}});
    all.push_back({{address("describe/done"), {int32_t(all.size())}}});
    for (const auto& b : packets(all)) use_.receivers.answer_only(*to, b);
    return {};
}

Outcome Commands::subscribe(const Call& c) {
    const char* usage = "subscribe needs a port (2-65535), optionally a lease of 1-60 seconds, and optionally what to get: all, touches or status, "
                        "with plain for no 64-bit arguments (\"touches plain\")";
    const auto port = c.args.empty() ? std::nullopt : whole_number(c.args[0]);
    if (!port || *port < 2 || *port > 65535) return refused(usage);
    size_t next = 1;
    int64_t seconds = kUsualLeaseSeconds;
    if (c.args.size() > next && !std::holds_alternative<std::string>(c.args[next])) {
        seconds = whole_number(c.args[next++]).value_or(0);
        if (seconds < 1 || seconds > kMaxLeaseSeconds) return refused(usage);
    }
    Wants wants;
    if (c.args.size() > next) {
        const std::string* words = std::get_if<std::string>(&c.args[next++]);
        if (!words || c.args.size() > next) return refused(usage);
        if (std::string p = read_wants(*words, wants); !p.empty()) return refused(p);
    }
    const Address to{c.from.ip, uint16_t(*port)};
    if (sends_to_itself(config().osc.listen, to))
        return refused("port " + std::to_string(to.port) + " is touch-to-osc's own, so it would send to itself: give the port your receiver listens on");
    expire_leases(c.now);
    const Lease* before = use_.receivers.leases().find(to);
    const bool as_before = before && before->wants == wants;
    const Leases::Outcome lease = use_.receivers.subscribe(to, int(seconds), c.now, wants);
    if (lease == Leases::Outcome::full)
        return refused("at most " + std::to_string(kMaxLeases) + " subscribers at once (" + address("subscribers") +
                       " lists them): one has to unsubscribe or let its lease run out");
    const std::string what = wants.text();
    use_.receivers.answer_only(to, packet({address("subscribed"), {int32_t(to.port), int32_t(seconds), what}}));
    if (!as_before) use_.announcer.receivers_changed(c.now);
    if (lease == Leases::Outcome::added)
        use_.events.say("subscriber", log::Level::notice, "subscriber",
                        to.text() + " added (lease " + std::to_string(seconds) + " s" + (what == "all" ? "" : ", " + what) + ")");
    return {};
}

Outcome Commands::unsubscribe(const Call& c) {
    const auto port = c.args.size() == 1 ? whole_number(c.args[0]) : std::nullopt;
    if (!port || *port < 1 || *port > 65535) return refused("unsubscribe needs the port it subscribed with");
    const Address to{c.from.ip, uint16_t(*port)};
    if (use_.receivers.unsubscribe(to)) lease_ended(to, "it unsubscribed", c.now);
    use_.receivers.answer_only(to, packet({address("unsubscribed"), {int32_t(to.port)}}));
    return {};
}

void Commands::lease_ended(const Address& of, const std::string& why, Nanos now) {
    use_.announcer.receivers_changed(now);
    use_.events.say("subscriber", log::Level::notice, "subscriber", of.text() + " ended (" + why + ")");
}

void Commands::expire_leases(Nanos now) {
    for (const auto& l : use_.receivers.expire(now)) lease_ended(l.to, "its lease ran out", now);
}

Outcome Commands::identify(const Call& c) {
    const auto seconds = mode_seconds(c.args);
    if (!seconds) return refused("identify needs a number of seconds: 1-60 to identify the screens (touches pause meanwhile), 0 to end it");
    return outcome_of(use_.modes.identify(*seconds, c.from, c.now));
}

Outcome Commands::calibrate(const Call& c) {
    const auto seconds = mode_seconds(c.args);
    if (!seconds) return refused("calibrate needs a number of seconds: 1-60 to calibrate the screen (its touches pause meanwhile), 0 to end it");
    return outcome_of(use_.modes.calibrate(c.screen, *seconds, c.from, c.now));
}

Outcome Commands::fit_calibration(const Call& c) {
    std::vector<CalPoint> points;
    std::vector<double> v;
    for (const auto& a : c.args) {
        const auto n = number(a);
        if (!n) return refused("calibration/fit takes numbers only");
        v.push_back(*n);
    }
    if (v.size() % 4 != 0 || v.size() < 4 * kMinCalPoints || v.size() > 4 * kMaxCalPoints)
        return refused("calibration/fit takes " + std::to_string(kMinCalPoints) + " to " + std::to_string(kMaxCalPoints) +
                       " points, four numbers each: x y where the target was shown, u v where it was touched");
    for (size_t k = 0; k < v.size(); k += 4) {
        const CalPoint p{v[k], v[k + 1], v[k + 2], v[k + 3]};
        if (std::min(p.x, p.y) < 0 || std::max(p.x, p.y) > 1) return refused("calibration/fit: x and y are where a target was shown, 0..1 of the display");
        if (std::min(p.u, p.v) < -1 || std::max(p.u, p.v) > 2)
            return refused("calibration/fit: u and v are where a target was touched, as calibration/touch reports it");
        points.push_back(p);
    }
    const auto fit = tto::fit_calibration(points);
    if (!fit) return refused(fit.error());
    char percent[16];
    std::snprintf(percent, sizeof percent, "%.1f%%", fit->worst * 100);
    if (fit->worst > 0.05)
        return refused(std::string("the touches do not line up with the targets: worst miss ") + percent + " of the screen (point " +
                       std::to_string(fit->worst_at + 1) + "); touch each target as it is shown and fit again");
    // copied, since the setting replaces it
    const DeviceConfig d = config().devices[c.screen];
    const DevInfo& info = use_.screens.info(c.screen);
    const bool turned = d.rotation == 90 || d.rotation == 270;
    const double worst_mm = fit->worst_mm(points, double(turned ? info.h_mm : info.w_mm), double(turned ? info.w_mm : info.h_mm));
    const Args six(fit->c.begin(), fit->c.end());
    if (Outcome o = set_device("calibration", Call{six, c.from, c.screen, c.now}); !o.ok) return refused("the fit does not work out: " + o.note);
    char note[96];
    if (worst_mm >= 0) std::snprintf(note, sizeof note, "fitted from %zu points: worst miss %s of the screen (%.1f mm)", points.size(), percent, worst_mm);
    else std::snprintf(note, sizeof note, "fitted from %zu points: worst miss %s of the screen", points.size(), percent);
    use_.receivers.answer(c.from, {address("device/" + d.id + "/calibration/fitted"), {float(fit->worst), float(worst_mm)}});
    use_.events.say(d.id + "/calibrate", log::Level::notice, "calibrate", d.label + ": calibration " + note + ", as asked by " + c.from.ip, d.id);
    return {true, note};
}

Outcome Commands::usb_reset(const Call& c) {
    if (!c.args.empty()) return refused("usb_reset takes no arguments");
    return outcome_of(use_.usb.ask_reset(c.screen, c.from.ip, c.now));
}

Outcome Commands::set_device(const std::string& name, const Call& c) {
    const DeviceConfig& d = config().devices[c.screen];
    const std::string at = "device/" + d.id + "/";
    const DeviceSetting* s = find_setting(device_settings(), name);
    if (!s && (is_only_sent(at + name) || use_.report.has(at + name)))
        return refused(name + " is reported by touch-to-osc and cannot be set" +
                       (name == "usb" || name == "port" || name == "name"
                            ? ": it is the screen read now; to choose which screen is read, set match_usb, match_serial or match_port"
                            : ""));
    if (!s) {
        std::vector<std::string> known;
        for (const auto& x : device_settings()) known.push_back(x.name);
        for (const auto& x : table()) {
            if (starts_with(x.address, "device/*/")) known.push_back(x.address + 9);
        }
        const std::string near = closest_name(name, known);
        return refused("unknown address" + (near.empty() ? "" : " (did you mean " + address(at + near) + "?)"));
    }
    const auto v = read_setting(c.args, *s);
    if (!v) return refused(v.error());
    const Value to = normal(*s, d, *v);
    Overrides next = use_.settings.overrides();
    next.devices[d.id].insert_or_assign(s->name, to);
    const std::string what = s->effect == Effect::turns_off ? d.id + (to.flag() ? " turned on" : " turned off")
                                                            : d.id + " " + s->name + " " + as_said(s->get(d)) + " -> " + as_said(to);
    return commit(std::move(next), c, what, d.id);
}

Outcome Commands::set_global(const GlobalSetting& s, const Call& c) {
    const auto v = read_setting(c.args, s);
    if (!v) return refused(v.error());
    const Value to = normal(s, config(), *v);
    Overrides next = use_.settings.overrides();
    next.global.insert_or_assign(s.name, to);
    const std::string name = s.name;
    const std::string then = name == "listen"   ? "; then touch-to-osc listens on " + to.text() + ": send commands there"
                             : name == "prefix" ? "; then every address starts with " + to.text()
                                                : std::string();
    return commit(std::move(next), c, name + " " + as_said(s.get(config())) + " -> " + as_said(to), "", then);
}

Outcome Commands::allow_host(const Call& c) {
    const std::string* ip = only_text(c.args);
    if (!ip) return refused("allowed_ips/add needs one IPv4 address");
    if (std::string p = host_problem(*ip); !p.empty()) return refused(p);
    if (!names_a_host(*ip))
        return refused(*ip + " is no host's address: give the one host's, or set open_to_any = true in " + use_.settings.config_path() +
                       " to let every host in");
    if (has(config().osc.allowed_ips, *ip)) return refused(*ip + " is already allowed");
    if (config().osc.allowed_ips.size() >= kMaxAllowedIps) return refused("at most " + std::to_string(kMaxAllowedIps) + " allowed hosts");
    Overrides next = use_.settings.overrides();
    drop(next.allowed_removed, *ip);
    drop(next.allowed_added, *ip);
    next.allowed_added.push_back(*ip);
    return commit(std::move(next), c, "allowed host " + *ip + " added");
}

Outcome Commands::remove_host(const Call& c) {
    const std::string* ip = only_text(c.args);
    if (!ip) return refused("allowed_ips/remove needs one IPv4 address");
    if (std::string p = host_problem(*ip); !p.empty()) return refused(p);
    if (!has(config().osc.allowed_ips, *ip)) return refused(*ip + " is not in allowed_ips");
    Overrides next = use_.settings.overrides();
    drop(next.allowed_added, *ip);
    drop(next.allowed_removed, *ip);
    next.allowed_removed.push_back(*ip);
    return commit(std::move(next), c, "allowed host " + *ip + " removed");
}

Outcome Commands::add_destination(const Call& c) {
    const std::string* text = c.args.empty() ? nullptr : std::get_if<std::string>(&c.args[0]);
    if (!text || (c.args.size() != 1 && c.args.size() != 3 && c.args.size() != 4))
        return refused("saved_destinations/add needs \"IP:PORT\", or \"IP:PORT\" touches status [plain] (each 0 or 1)");
    if (std::string p = destination_problem(*text); !p.empty()) return refused("the destination " + p);
    DestinationConfig d;
    d.address = *parse_address(*text);
    bool* const flags[] = {&d.touches, &d.status, &d.plain};
    for (size_t i = 1; i < c.args.size(); ++i) {
        const auto v = whole_number(c.args[i]);
        if (!v || (*v != 0 && *v != 1)) return refused("touches, status and plain must each be 0 or 1");
        *flags[i - 1] = *v == 1;
    }
    const std::string at = d.address.text();
    if (!d.touches && !d.status) return refused("a destination needs touches or status, or both");
    if (!names_a_host(d.address.ip)) return refused(at + " names no host: give the receiver's address");
    if (sends_to_itself(config().osc.listen, d.address)) return refused(at + " is touch-to-osc's own listen address: give the receiver's address");
    if (config().destination(d.address)) return refused(at + " is already a saved destination");
    if (config().destinations.size() >= kMaxDestinations) return refused("at most " + std::to_string(kMaxDestinations) + " saved destinations");
    Overrides next = use_.settings.overrides();
    next.destinations_added.push_back(d);
    return commit(std::move(next), c, "saved destination " + d.text() + " added");
}

Outcome Commands::remove_destination(const Call& c) {
    const std::string* text = only_text(c.args);
    if (!text) return refused("saved_destinations/remove needs \"IP:PORT\"");
    if (std::string p = destination_problem(*text); !p.empty()) return refused("the destination " + p);
    const Address a = *parse_address(*text);
    const std::string at = a.text();
    if (!config().destination(a)) return refused(at + " is not a saved destination");
    Overrides next = use_.settings.overrides();
    auto& added = next.destinations_added;
    added.erase(std::remove_if(added.begin(), added.end(), [&](const DestinationConfig& d) { return d.address == a; }), added.end());
    drop(next.destinations_removed, at);
    next.destinations_removed.push_back(at);
    return commit(std::move(next), c, "saved destination " + at + " removed");
}

Outcome Commands::add_device(const Call& c) {
    const char* usage = "devices/add needs an id, a usb id (vvvv:pppp) and a USB port: \"screen2\" \"0712:0009\" \"3-4\" (one of the two may be \"\")";
    if (c.args.size() != 3) return refused(usage);
    for (const auto& a : c.args) {
        if (!std::holds_alternative<std::string>(a)) return refused(usage);
    }
    DeviceConfig d;
    d.id = d.label = std::get<std::string>(c.args[0]);
    if (std::string p = device_id_problem(d.id); !p.empty()) return refused("the id " + p);
    if (config().device(d.id)) return refused("there is a device " + d.id + " already");
    if (config().devices.size() >= kMaxDevices) return refused("at most " + std::to_string(kMaxDevices) + " devices");
    size_t given = 1;
    for (const char* name : {"match_usb", "match_port"}) {
        const DeviceSetting& s = *find_setting(device_settings(), name);
        const auto v = read_setting({c.args[given++]}, s);
        if (!v) return refused(v.error());
        s.set(d, *v);
    }
    if (!d.names_a_screen()) return refused("device " + d.id + " would match nothing: give a usb id or a port");
    Overrides next = use_.settings.overrides();
    // whatever was saved for an earlier device of this id was about another screen
    next.unused_devices.erase(d.id);
    if (has(next.devices_removed, d.id)) {
        drop(next.devices_removed, d.id);
        for (const char* name : {"match_usb", "match_serial", "match_port"})
            next.devices[d.id].insert_or_assign(name, find_setting(device_settings(), name)->get(d));
    } else {
        next.devices_added.push_back(d);
    }
    return commit(std::move(next), c, "device " + d.id + " added (" + d.match_text() + ")", "", "; then touch-to-osc reads " + d.id + " too");
}

Outcome Commands::remove_device(const Call& c) {
    const std::string* id = only_text(c.args);
    if (!id) return refused("devices/remove needs the id of a device");
    if (!config().device(*id))
        return refused(text_problem(*id, 32).empty() ? "no device " + *id + " (devices: " + config().device_ids() + ")"
                                                     : std::string("no device by that name"));
    if (config().devices.size() == 1) return refused(*id + " is the only device: touch-to-osc needs at least one");
    Overrides next = use_.settings.overrides();
    auto& added = next.devices_added;
    added.erase(std::remove_if(added.begin(), added.end(), [&](const DeviceConfig& d) { return d.id == *id; }), added.end());
    drop(next.devices_removed, *id);
    next.devices_removed.push_back(*id);
    return commit(std::move(next), c, "device " + *id + " removed", "", "; then touch-to-osc no longer reads " + *id);
}

Outcome Commands::forget_setting(const Call& c) {
    if (c.args.empty()) return commit(Overrides(), c, "every saved setting forgotten: back to the config file");
    const std::string* name = only_text(c.args);
    if (!name) return refused("settings/forget takes the name of one setting (as " + address("overrides") + " lists them), or nothing to forget them all");
    Overrides next = use_.settings.overrides();
    if (!forget_override(next, *name))
        return refused("nothing is saved " + (text_problem(*name, 128).empty() ? "for " + *name : std::string("under that name")));
    return commit(std::move(next), c, *name + " forgotten: back to the config file");
}

Outcome Commands::commit(Overrides next, const Call& c, std::string what, std::string device, std::string then) {
    auto change = use_.settings.plan(std::move(next), c.from.ip);
    if (!change) return refused(change.error());
    if (change->changes_nothing) return {};
    const std::string note = outdated_calibrations(config(), change->config, prefix_);
    if (change->needs_restart) return begin_restart(Pending{c.from, std::move(*change), std::move(what), with_note(then, note)}, c.now);
    const Config before = config();
    use_.settings.take(std::move(*change), c.now);
    take_effect(before, c.now);
    use_.events.say("settings", log::Level::notice, "settings", with_note(what + ", from " + c.from.ip, note), device);
    return {true, note};
}

void Commands::take_effect(const Config& before, Nanos now) {
    const Config& to = config();
    log::Level level = log::min_level();
    if (log::parse_level(to.log.level.c_str(), level)) log::set_min_level(level);
    for (size_t i = 0; i < to.devices.size(); ++i) {
        if (!differ(before.devices[i], to.devices[i])) continue;
        use_.screens.apply(i, before.devices[i], to.devices[i]);
        use_.usb.config_changed(i, to.devices[i]);
        if (differ(before.devices[i], to.devices[i], Effect::reopens)) use_.watch.look_soon();
    }
    if (!(before.destinations == to.destinations)) {
        use_.receivers.set_destinations(to.destinations);
        use_.announcer.receivers_changed(now);
    }
    for (const std::string& ip : before.osc.allowed_ips) {
        if (to.allows(ip)) continue;
        for (const auto& l : use_.receivers.end_of_host(ip)) lease_ended(l.to, "its host is no longer allowed", now);
    }
}

Outcome Commands::restart(const Call& c) {
    if (!c.args.empty()) return refused("restart takes no arguments");
    return begin_restart(Pending{c.from, std::nullopt, "", ""}, c.now);
}

Outcome Commands::begin_restart(Pending p, Nanos now) {
    SettingsStore& settings = use_.settings;
    if (p.change && !settings.can_save())
        return refused("changes made over OSC are not saved here (paths.settings is empty), so the restart that applies this would lose it: change it in " +
                       settings.config_path());
    if (use_.usb.reset_asked()) return refused("a USB reset is running, and touch-to-osc does not restart in the middle of one: try it again in a moment");
    const Restarter::Plan plan{config().osc.listen, settings.store().path(), p.change ? settings.text_with(*p.change) : settings.text_now(),
                               p.change.has_value()};
    if (Status s = use_.restarter.begin(plan, now); !s) return refused((p.change ? "touch-to-osc keeps running as it is: " : "") + s.error());
    pending_ = std::move(p);
    Outcome o;
    o.later = true;
    return o;
}

std::optional<Outcome> Commands::restart_checked(Nanos now) {
    auto checked = use_.restarter.outcome(now);
    if (!checked || !pending_) return std::nullopt;
    Pending p = std::move(*pending_);
    pending_.reset();
    if (!checked->status) {
        // the settings in effect go back into the file, whatever became of the ones that were to replace them
        if (checked->touched_settings) use_.settings.store().changed(now, true);
        return refused("touch-to-osc keeps running as it is: " + checked->status.error());
    }
    restarts_ = true;
    if (!p.change) {
        use_.events.say("restart", log::Level::notice, "restart",
                        "restarting, as asked by " + p.from.ip + ": every contact is cancelled, then touch-to-osc starts again from " +
                            use_.settings.config_path() + " and its saved settings");
        return Outcome();
    }
    use_.settings.leave_to_next_run(std::move(*p.change));
    use_.events.say("settings", log::Level::notice, "settings", p.what + ", from " + p.from.ip + "; touch-to-osc restarts to apply it");
    use_.events.say("restart", log::Level::notice, "restart",
                    "restarting to apply " + p.what + ", as asked by " + p.from.ip + ": every contact is cancelled" + p.then);
    return Outcome{true, "restarting to apply it" + p.then};
}

}
