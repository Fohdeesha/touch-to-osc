#include "config/settings_file.h"

#include "config/loose_toml.h"
#include "config/strict_toml.h"
#include "core/file.h"
#include "core/process.h"
#include "core/text.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <sys/stat.h>
#include <type_traits>
#include <unistd.h>

namespace tto {

namespace {

void put(toml::table& t, const std::string& key, const Value& value) {
    value.visit([&](const auto& v) {
        if constexpr (std::is_same_v<std::decay_t<decltype(v)>, Numbers>) {
            toml::array a;
            for (double x : v) a.push_back(x);
            t.insert(key, std::move(a));
        } else {
            t.insert(key, v);
        }
    });
}

toml::table values_table(const Values& values) {
    toml::table t;
    for (const auto& [name, v] : values) put(t, name, v);
    return t;
}

void put_devices(toml::table& t, const std::map<std::string, Values>& devices) {
    if (devices.empty()) return;
    if (!t.contains("device")) t.insert("device", toml::table{});
    for (const auto& [id, values] : devices) t["device"].as_table()->insert(id, values_table(values));
}

void put_list(toml::table& t, const char* key, const std::vector<std::string>& items) {
    if (items.empty()) return;
    toml::array a;
    for (const auto& s : items) a.push_back(s);
    t.insert(key, std::move(a));
}

std::string numbered(const std::string& list, size_t place) { return list + "[" + std::to_string(place) + "]"; }

struct SettingsReader {
    StrictTable root;
    const Config& file;
    SavedSettings out;

    SettingsReader(const toml::table& t, const Config& f) : root(&t, ""), file(f) {}

    void read() {
        read_values(root, global_settings(), file, out.overrides.global);
        root.tables(
            "devices_added", kMaxDevices, [](const toml::node&, size_t place) { return numbered("devices_added", place); },
            [&](StrictTable& t) { out.overrides.devices_added.push_back(added_device(t)); });
        root.texts("devices_removed", out.overrides.devices_removed, kMaxDevices, 32);
        read_ips("allowed_ips_added", out.overrides.allowed_added);
        read_ips("allowed_ips_removed", out.overrides.allowed_removed);
        root.tables(
            "saved_destinations_added", kMaxDestinations, [](const toml::node&, size_t place) { return numbered("saved_destinations_added", place); },
            [&](StrictTable& t) {
                DestinationConfig d;
                read_destination(t, d);
                out.overrides.destinations_added.push_back(d);
            });
        root.texts("saved_destinations_removed", out.overrides.destinations_removed, kMaxDestinations, 64);
        for (const auto& a : out.overrides.destinations_removed) root.check("saved_destinations_removed", destination_problem(a));
        read_devices(root, out.overrides.devices);
        // only a comparison goes by these, so what is wrong with them is no reason to refuse the settings
        if (const toml::node* n = root.take("config_values")) {
            FileValues said;
            StrictTable t(n, "config_values");
            read_values(t, global_settings(), file, said.global);
            read_devices(t, said.devices);
            t.finish();
            if (t.ok()) out.file_said = std::move(said);
        }
        root.finish();
    }

    template <typename T>
    void read_values(StrictTable& t, const std::vector<Setting<T>>& table, const T& on, Values& values, const std::string& of = "") {
        for (const auto& s : table) {
            auto v = t.value(s.name, s.kind, s.max_length);
            // versions before 0.8 saved one of these when asked to
            if (v && s.kind == Kind::numbers && is_flat_calibration(v->numbers())) {
                out.notes.push_back("device/" + of + "/" + s.name + ": the calibration saved over OSC would put every touch on one line, so it is dropped");
                out.rewrite = true;
            } else if (v && t.check(s.name, s.problem ? s.problem(*v) : "")) {
                values.emplace(s.name, normal(s, on, *v));
            }
        }
    }

    DeviceConfig added_device(StrictTable& t) {
        DeviceConfig d;
        t.text("id", d.id, 32);
        if (t.ok() && d.id.empty()) t.fail("id", "is missing");
        t.check("id", device_id_problem(d.id));
        for (const char* key : {"match_usb", "match_port"}) {
            const DeviceSetting& s = *find_setting(device_settings(), key);
            if (auto v = t.setting(key, s)) s.set(d, *v);
        }
        if (t.ok() && !d.names_a_screen()) t.fail("", "matches nothing: it needs match_usb or match_port");
        for (const auto& x : out.overrides.devices_added) {
            if (x.id == d.id) t.fail("id", quoted(d.id) + " is listed twice");
        }
        d.label = d.id;
        return d;
    }

    void read_ips(const char* key, std::vector<std::string>& ips) {
        root.texts(key, ips, kMaxAllowedIps, 64);
        for (const auto& ip : ips) root.check(key, host_problem(ip));
    }

    void read_devices(StrictTable& in, std::map<std::string, Values>& devices) {
        in.table("device", [&](StrictTable& all) {
            for (const auto& id : all.keys()) {
                all.table(id, [&](StrictTable& t) {
                    DeviceConfig on;
                    on.id = on.label = id;
                    Values values;
                    read_values(t, device_settings(), on, values, id);
                    if (!values.empty()) devices[id] = std::move(values);
                });
            }
        });
    }
};

class Reconciler {
public:
    Reconciler(SavedSettings& s, const Config& file) : s_(s), o_(s.overrides), file_(file) {}

    void run(bool file_wins) {
        settings_of_unknown_devices();
        const Overrides read = o_;
        const FileValues said = s_.file_said;
        added_devices_now_in_the_file();
        if (file_wins) edits_made_since();
        no_device_left();
        devices_matching_nothing();
        every_host_locked_out();
        sending_to_itself();
        destinations_now_in_the_file();
        more_than_there_can_be();
        o_ = without_idle(o_, {&file_});
        // also for a file from a version that did not keep what the config said: the rule holds from now on
        if (file_wins) note_file_values(o_, o_, file_, s_.file_said);
        s_.rewrite = file_wins && (s_.rewrite || o_ != read || !(s_.file_said == said));
    }

private:
    void say(const std::string& note) { s_.notes.push_back(note); }

    void added_devices_now_in_the_file() {
        for (const auto& d : o_.devices_added) {
            if (!file_.device(d.id)) continue;
            say("device " + quoted(d.id) + " was added over OSC and the config file has one by that id now: the config file's applies" +
                (o_.devices.erase(d.id) ? ", and what was changed for it over OSC is dropped" : ""));
        }
    }

    void settings_of_unknown_devices() {
        for (auto it = o_.devices.begin(); it != o_.devices.end();) {
            const std::string& id = it->first;
            bool added = std::any_of(o_.devices_added.begin(), o_.devices_added.end(), [&](const DeviceConfig& d) { return d.id == id; });
            if (file_.device(id) || added) {
                ++it;
                continue;
            }
            say("saved settings for device " + quoted(id) + " are kept but not used: no [[device]] in the config has that id now; put the id back, or " +
                "send settings/forget device/" + id + " to drop them");
            o_.unused_devices[id] = std::move(it->second);
            it = o_.devices.erase(it);
        }
    }

    template <typename T>
    void edits_made_since(const std::vector<Setting<T>>& table, const std::string& before_name, const T& now, Values& over, Values& said) {
        for (const auto& s : table) {
            auto o = over.find(s.name), was = said.find(s.name);
            if (o == over.end() || was == said.end() || was->second == s.get(now)) continue;
            const std::string file = shown(s.get(now));
            say(before_name + s.name + ": the config file changed from " + shown(was->second) + " to " + file + " after " + shown(o->second) +
                " was saved over OSC, so the config file's " + file + " applies now");
            over.erase(o);
            said.erase(was);
        }
    }

    void edits_made_since() {
        edits_made_since(global_settings(), "", file_, o_.global, s_.file_said.global);
        for (const auto& d : file_.devices) {
            auto o = o_.devices.find(d.id);
            auto was = s_.file_said.devices.find(d.id);
            if (o != o_.devices.end() && was != s_.file_said.devices.end())
                edits_made_since(device_settings(), "device/" + d.id + "/", d, o->second, was->second);
        }
    }

    void no_device_left() {
        if (!listed_devices(file_, o_).empty()) return;
        o_.devices_removed.clear();
        say("the devices removed over OSC are all the config file has now, which would leave no device: they are read again");
    }

    void devices_matching_nothing() {
        const Config now = apply_overrides(file_, o_);
        for (const auto& d : now.devices) {
            auto over = o_.devices.find(d.id);
            if (d.names_a_screen() || over == o_.devices.end()) continue;
            for (const char* key : {"match_usb", "match_port"}) over->second.erase(key);
            say("device/" + d.id +
                ": its match_usb and match_port saved over OSC would leave it matching nothing with the config file as it is now, so the config file's apply");
        }
    }

    void every_host_locked_out() {
        if (file_.osc.open_to_any || !apply_overrides(file_, o_).osc.allowed_ips.empty()) return;
        o_.allowed_removed.clear();
        say("the hosts taken off the allowed hosts over OSC are all the config file allows now, which would lock out every host: they are allowed again");
    }

    void sending_to_itself() {
        auto to_itself = [&](const Config& c) { return [listen = c.osc.listen](const DestinationConfig& d) { return sends_to_itself(listen, d.address); }; };
        Config now = apply_overrides(file_, o_);
        if (o_.global.count("listen") && std::any_of(now.destinations.begin(), now.destinations.end(), to_itself(now))) {
            o_.global.erase("listen");
            say("the listen address saved over OSC is the address of a destination now: the config file's listen applies");
            now = apply_overrides(file_, o_);
        }
        auto from = std::remove_if(o_.destinations_added.begin(), o_.destinations_added.end(), to_itself(now));
        if (from == o_.destinations_added.end()) return;
        o_.destinations_added.erase(from, o_.destinations_added.end());
        say("a destination saved over OSC is touch-to-osc's own listen address now: it is dropped");
    }

    void destinations_now_in_the_file() {
        for (const auto& d : o_.destinations_added) {
            const DestinationConfig* in_file = file_.destination(d.address);
            if (!in_file || has(o_.destinations_removed, d.address.text())) continue;
            if (*in_file == d) continue;
            say("destination " + d.text() + " was saved over OSC and the config file has " + in_file->text() + " now: the config file's applies");
        }
    }

    void more_than_there_can_be() {
        const Config now = apply_overrides(file_, o_);
        auto left_out = [&](const std::string& what, size_t most, const char* things) {
            say(what + " was saved over OSC and is not used: with the config file as it is now there would be more than " + std::to_string(most) + " " +
                things);
        };
        for (const auto& d : o_.devices_added) {
            if (!now.device(d.id)) left_out("device " + quoted(d.id), kMaxDevices, "devices");
        }
        for (const auto& d : o_.destinations_added) {
            if (!now.destination(d.address)) left_out("destination " + d.address.text(), kMaxDestinations, "destinations");
        }
        for (const auto& ip : o_.allowed_added) {
            if (!has(now.osc.allowed_ips, ip)) left_out("allowed host " + ip, kMaxAllowedIps, "allowed hosts");
        }
    }

    SavedSettings& s_;
    Overrides& o_;
    const Config& file_;
};

}

std::string settings_text(const Overrides& o, const FileValues& said, const std::string& config_path) {
    toml::table t = values_table(o.global);
    put_list(t, "allowed_ips_added", o.allowed_added);
    put_list(t, "allowed_ips_removed", o.allowed_removed);
    if (!o.destinations_added.empty()) {
        toml::array a;
        for (const auto& d : o.destinations_added) {
            toml::table one{{"address", d.address.text()}, {"touches", d.touches}, {"status", d.status}};
            if (d.plain) one.insert("plain", true);
            a.push_back(std::move(one));
        }
        t.insert("saved_destinations_added", std::move(a));
    }
    put_list(t, "saved_destinations_removed", o.destinations_removed);
    if (!o.devices_added.empty()) {
        toml::array a;
        for (const auto& d : o.devices_added)
            a.push_back(toml::table{{"id", d.id}, {"match_usb", d.match_usb ? d.match_usb->text() : std::string()}, {"match_port", d.match_port}});
        t.insert("devices_added", std::move(a));
    }
    put_list(t, "devices_removed", o.devices_removed);
    put_devices(t, o.devices);
    put_devices(t, o.unused_devices);
    if (!said.empty()) {
        toml::table v = values_table(said.global);
        put_devices(v, said.devices);
        t.insert("config_values", std::move(v));
    }
    return "# Written by touch-to-osc: the settings changed over OSC, on top of " + printable(config_path) + ".\n" +
           "# They win over that file, unless the file's own value was changed after the setting was saved here\n"
           "# (config_values says what the file said then). Send <prefix>/settings/forget to drop them,\n"
           "# or delete this file and restart.\n\n" +
           plain_toml(t) + "\n";
}

Result<SavedSettings> parse_settings(const std::string& text, const std::string& source, const Config& file, bool file_wins) {
    auto parsed = parse_toml(text, source);
    if (!parsed) return err(parsed.error());
    SettingsReader r(*parsed, file);
    r.read();
    if (!r.root.ok()) return err(source + ": " + r.root.error());
    Reconciler(r.out, file).run(file_wins);
    return std::move(r.out);
}

SavedSettings load_settings(const Config& file, bool file_wins) {
    SavedSettings out;
    const std::string& path = file.paths.settings;
    struct stat st{};
    if (path.empty() || stat(path.c_str(), &st) != 0) return out;
    out.file_exists = true;
    if (access(path.c_str(), R_OK) != 0 && (errno == EACCES || errno == EPERM)) {
        out.no_permission = true;
        out.problem =
            "the saved settings in " + path + " cannot be read (permission denied): touch-to-osc runs without them; run it as root, as its service does";
        return out;
    }
    auto text = read_file(path, 4 * kMaxConfigBytes);
    Result<SavedSettings> parsed = text ? parse_settings(*text, path, file, file_wins) : Result<SavedSettings>(err(text.error()));
    if (parsed) {
        parsed->file_exists = true;
        return std::move(*parsed);
    }
    out.refused = true;
    out.problem = (text ? "the settings file was refused: " : "the settings file cannot be read: ") + parsed.error();
    if (!text) return out;
    // a screen someone turned off must not come on because of a typing mistake elsewhere in the file
    auto said = loose_values(*text);
    for (const auto& d : file.devices) {
        auto enabled = said.find("device." + d.id + ".enabled");
        if (!d.enabled || enabled == said.end() || enabled->second != "false") continue;
        out.overrides.devices[d.id].emplace("enabled", Value(false));
        out.problem += "; device " + d.id + " stays turned off as it was saved";
    }
    return out;
}

void set_aside(const std::string& path, SavedSettings& s) {
    const std::string aside = path + ".refused";
    if (std::rename(path.c_str(), aside.c_str()) != 0) {
        s.problem += "; setting it aside failed (" + errno_str() + ") and touch-to-osc runs on the config file";
        return;
    }
    s.problem += "; it was set aside as " + aside + " and touch-to-osc runs on the config file: set those settings again, or fix " + aside +
                 ", rename it back to " + path + " and restart touch-to-osc";
    s.file_exists = false;
}

}
