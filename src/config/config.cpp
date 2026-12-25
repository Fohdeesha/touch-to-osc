#include "config/config.h"

#include "config/setting.h"
#include "config/strict_toml.h"
#include "core/file.h"
#include "core/text.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <set>

namespace tto {

namespace {

// errors name a table by what it says it is: device "screen" (the 2nd [[device]])
std::string table_name(const toml::node& n, size_t place, const std::string& kind, const char* named_by) {
    std::string where = "the " + ordinal(place) + " [[" + kind + "]]";
    const toml::table* t = n.as_table();
    const toml::node* v = t ? t->get(named_by) : nullptr;
    if (!v || !v->is_string()) return where;
    const std::string& s = v->as_string()->get();
    if (s.empty() || !text_problem(s, 32).empty()) return where;
    return kind + " " + quoted(s) + " (" + where + ")";
}

void read_global(StrictTable& t, const char* key, const char* name, Config& c) {
    const GlobalSetting& s = *find_setting(global_settings(), name);
    if (auto v = t.setting(key, s)) s.set(c, *v);
}

void read_device(StrictTable& t, DeviceConfig& d) {
    t.text("id", d.id, 32);
    if (t.ok() && d.id.empty()) t.fail("id", "is missing: give the device a short name such as \"screen\"");
    t.check("id", device_id_problem(d.id));
    d.label = d.id;
    for (const auto& s : device_settings()) {
        std::string key = s.name;
        if (s.older_name && t.holds(s.older_name)) {
            if (t.holds(key)) t.fail(s.older_name, "is the older name of " + key + ": give one of them");
            key = s.older_name;
        }
        if (auto v = t.setting(key, s)) s.set(d, *v);
    }
    if (t.ok() && !d.names_a_screen())
        t.fail("", "says nothing about which device to read: set match_usb (vendor:product) or match_port (both are shown by touch-to-osc --list)");
}

std::string paths_problem(const Config::Paths& p, const std::string& config) {
    if (!p.settings.empty() && !p.state.empty() && same_file(p.settings, p.state)) return "settings and state must be two different files";
    for (const std::string& f : {p.settings, p.state}) {
        if (!f.empty() && same_file(f, config)) return "settings and state must not be the config file itself: touch-to-osc never writes that";
    }
    return {};
}

bool could_read_the_same_screen(const DeviceConfig& a, const DeviceConfig& b) {
    bool usb = !a.match_usb || !b.match_usb || *a.match_usb == *b.match_usb;
    bool serial = a.match_serial.empty() || b.match_serial.empty() || a.match_serial == b.match_serial;
    bool port = a.match_port.empty() || b.match_port.empty() || a.match_port == b.match_port;
    return usb && serial && port;
}

}

std::string UsbId::text() const {
    char b[16];
    std::snprintf(b, sizeof b, "%04x:%04x", vendor, product);
    return b;
}

std::optional<UsbId> parse_usb_id(const std::string& s) {
    if (s.size() != 9 || s[4] != ':') return std::nullopt;
    for (size_t i = 0; i < s.size(); ++i) {
        if (i != 4 && !std::isxdigit((unsigned char)s[i])) return std::nullopt;
    }
    return UsbId{uint16_t(std::strtoul(s.c_str(), nullptr, 16)), uint16_t(std::strtoul(s.c_str() + 5, nullptr, 16))};
}

std::string DestinationConfig::text() const { return address.text() + (touches ? " touches" : "") + (status ? " status" : "") + (plain ? " plain" : ""); }

std::string DeviceConfig::match_text() const {
    std::vector<std::string> parts;
    if (match_usb) parts.push_back("usb " + match_usb->text());
    if (!match_serial.empty()) parts.push_back("serial " + match_serial);
    if (!match_port.empty()) parts.push_back("port " + match_port);
    return joined(parts);
}

const DeviceConfig* Config::device(const std::string& id) const {
    auto d = std::find_if(devices.begin(), devices.end(), [&](const DeviceConfig& x) { return x.id == id; });
    return d == devices.end() ? nullptr : &*d;
}

const DestinationConfig* Config::destination(const Address& at) const {
    auto d = std::find_if(destinations.begin(), destinations.end(), [&](const DestinationConfig& x) { return x.address == at; });
    return d == destinations.end() ? nullptr : &*d;
}

bool Config::allows(const std::string& ip) const { return osc.open_to_any || has(osc.allowed_ips, ip); }

std::string Config::device_ids() const {
    return joined(devices, [](const DeviceConfig& d) { return d.id; });
}

std::string text_problem(const std::string& v, size_t max_len) {
    if (v.size() > max_len) return "is too long (at most " + std::to_string(max_len) + " characters)";
    return printable(v) == v ? "" : "may only use printable ASCII characters";
}

std::string usb_id_problem(const std::string& v) {
    return v.empty() || parse_usb_id(v) ? "" : "must be vendor:product in hex, like \"0712:0009\" (touch-to-osc --list shows it)";
}

std::string device_id_problem(const std::string& v) {
    if (v.empty() || v.size() > 32 || v.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-") != std::string::npos)
        return "may only use a-z, 0-9, _ and - (it becomes part of OSC addresses), at most 32 of them";
    // touches go to <prefix>/<id>/down: an id that is also the first part of the daemon's own addresses would mix the two
    static const std::vector<std::string> taken = {"device", "devices", "status", "settings", "describe", "allowed_ips", "saved_destinations"};
    if (has(taken, v)) return quoted(v) + " is a name touch-to-osc uses in its own addresses: choose another, such as \"screen1\"";
    return {};
}

std::string host_problem(const std::string& ip) {
    if (valid_ip(ip)) return {};
    return (text_problem(ip, 64).empty() ? "'" + ip + "'" : std::string("that")) + " is not an IPv4 address";
}

bool names_a_host(const std::string& ip) { return ip != "0.0.0.0" && ip != "255.255.255.255"; }

std::string destination_problem(const std::string& v) {
    auto a = parse_address(v);
    if (!a) return "must be an IPv4 address and a port, like \"192.168.1.27:9481\"";
    return a->ip == "0.0.0.0" ? "must name a host, not 0.0.0.0" : "";
}

Result<Config> parse_config(const std::string& toml_text, const std::string& source, const std::string& path) {
    auto parsed = parse_toml(toml_text, source);
    if (!parsed) return err(parsed.error());
    Config c;
    StrictTable root(&*parsed, "");
    root.table("osc", [&](StrictTable& t) {
        read_global(t, "listen", "listen", c);
        read_global(t, "prefix", "prefix", c);
        t.texts("allowed_ips", c.osc.allowed_ips, kMaxAllowedIps, 64);
        for (const auto& ip : c.osc.allowed_ips) t.check("allowed_ips", host_problem(ip));
        t.flag("open_to_any", c.osc.open_to_any);
    });
    root.table("log", [&](StrictTable& t) { read_global(t, "level", "log_level", c); });
    root.table("paths", [&](StrictTable& t) {
        if (t.text("settings", c.paths.settings, 256) && !c.paths.settings.empty() && c.paths.settings[0] != '/')
            t.fail("settings", "must be an absolute path, or \"\" to keep changes made over OSC only until a restart");
        if (t.text("state", c.paths.state, 256) && !c.paths.state.empty() && c.paths.state[0] != '/')
            t.fail("state", "must be an absolute path, or \"\" to keep nothing between runs");
    });
    if (root.ok()) root.check("paths", paths_problem(c.paths, path));
    root.tables(
        "destination", kMaxDestinations, [](const toml::node& n, size_t place) { return table_name(n, place, "destination", "address"); },
        [&](StrictTable& t) {
            DestinationConfig d;
            read_destination(t, d);
            c.destinations.push_back(d);
        });
    root.tables(
        "device", kMaxDevices, [](const toml::node& n, size_t place) { return table_name(n, place, "device", "id"); },
        [&](StrictTable& t) {
            DeviceConfig d;
            read_device(t, d);
            c.devices.push_back(std::move(d));
        });
    root.finish();
    auto refuse = [&](const std::string& why) { return err(source + ": " + why); };
    if (!root.ok()) return refuse(root.error());
    if (c.osc.allowed_ips.empty() && !c.osc.open_to_any)
        return refuse(
            "osc.allowed_ips is empty: list the hosts that may subscribe and send commands (\"127.0.0.1\" for this machine), or set open_to_any = true");
    if (c.devices.empty()) return refuse("there is no [[device]]: add one for each touchscreen (see config.example.toml)");
    std::set<std::string> seen;
    for (const auto& d : c.devices) {
        if (!seen.insert(d.id).second) return refuse("two devices are called " + quoted(d.id) + ": every device id must be different");
    }
    seen.clear();
    for (const auto& d : c.destinations) {
        if (!seen.insert(d.address.text()).second) return refuse("destination " + d.address.text() + " is listed twice");
    }
    return c;
}

std::vector<std::string> config_warnings(const Config& c) {
    std::vector<std::string> out;
    if (is_no_file(c.paths.settings))
        out.push_back("paths.settings is " + c.paths.settings +
                      ", which is no file, so changes made over OSC are lost at a restart: \"\" does the same without errors");
    if (is_no_file(c.paths.state))
        out.push_back("paths.state is " + c.paths.state + ", which is no file, so nothing is kept between runs: \"\" does the same without errors");
    for (const auto& ip : c.osc.allowed_ips) {
        if (!names_a_host(ip))
            out.push_back("osc.allowed_ips has " + ip + ", which is no host's address and lets nobody in: open_to_any = true lets every host in");
    }
    for (const auto& d : c.destinations) {
        if (!names_a_host(d.address.ip))
            out.push_back("destination " + d.address.text() + " names no host, and nothing can be sent there: give the receiver's address");
        if (sends_to_itself(c.osc.listen, d.address))
            out.push_back("destination " + d.address.text() +
                          " is touch-to-osc's own listen address, so it sends to itself: give the receiver's address instead");
    }
    for (size_t i = 0; i < c.devices.size(); ++i) {
        const DeviceConfig& a = c.devices[i];
        const bool with_usb = a.match_port.size() > 3 && starts_with(a.match_port, "usb") && std::isdigit((unsigned char)a.match_port[3]);
        if (starts_with(a.match_port, "/") || with_usb)
            out.push_back("device " + a.id + ": match_port " + quoted(a.match_port) +
                          " is no USB port, so it matches nothing: a port is written like 3-3 or 1-1.4, as sudo touch-to-osc --list shows it");
        for (size_t j = i + 1; j < c.devices.size(); ++j) {
            const DeviceConfig& b = c.devices[j];
            if (!could_read_the_same_screen(a, b)) continue;
            if (!a.match_port.empty() && a.match_port == b.match_port)
                out.push_back("devices " + a.id + " and " + b.id + " both name port " + a.match_port +
                              ": only one of them can read the screen there; give each its own port");
            else if (a.match_port.empty() && b.match_port.empty())
                out.push_back(
                    "devices " + a.id + " and " + b.id + " can both read the same touchscreen (" + a.match_text() + " / " + b.match_text() +
                    "), so which screen each reads depends on the order of the USB ports: set match_port for each; touch-to-osc --list shows the ports");
        }
    }
    return out;
}

Result<std::string> read_config(const std::string& path) {
    bool too_large = false;
    auto text = read_file(path, kMaxConfigBytes, &too_large);
    if (text) return text;
    return err(text.error() +
               (too_large ? " (a config file is a few kilobytes: is this the right file?)" : " (check the path, and that the file is readable)"));
}

Result<Config> load_config(const std::string& path) {
    auto text = read_config(path);
    if (!text) return err(text.error());
    return parse_config(*text, path, path);
}

}
