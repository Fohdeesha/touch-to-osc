#include "config/overrides.h"

#include "core/text.h"

#include <algorithm>

namespace tto {

namespace {

template <typename List, typename Pred>
void drop_if(List& list, Pred pred) {
    list.erase(std::remove_if(list.begin(), list.end(), pred), list.end());
}

const DeviceConfig* find(const std::vector<DeviceConfig>& devices, const std::string& id) {
    auto d = std::find_if(devices.begin(), devices.end(), [&](const DeviceConfig& x) { return x.id == id; });
    return d == devices.end() ? nullptr : &*d;
}

template <typename T>
void drop_equal(const std::vector<Setting<T>>& table, Values& values, const std::vector<const T*>& to) {
    for (const auto& s : table) {
        const auto v = values.find(s.name);
        if (v != values.end() && std::all_of(to.begin(), to.end(), [&](const T* t) { return v->second == s.get(*t); })) values.erase(v);
    }
}

template <typename T>
void note(const std::vector<Setting<T>>& table, const Values& before, const Values& after, const T* file, Values& said) {
    for (const auto& s : table) {
        auto now = after.find(s.name), was = before.find(s.name);
        if (now == after.end()) {
            said.erase(s.name);
        } else if (file && (was == before.end() || was->second != now->second || !said.count(s.name))) {
            said.insert_or_assign(s.name, s.get(*file));
        }
    }
}

const Values& values_for(const std::map<std::string, Values>& all, const std::string& id) {
    static const Values none;
    auto it = all.find(id);
    return it == all.end() ? none : it->second;
}

}

bool Overrides::empty() const { return *this == Overrides(); }

bool Overrides::operator==(const Overrides& o) const {
    auto same_device = [](const DeviceConfig& a, const DeviceConfig& b) { return a.id == b.id && a.match_text() == b.match_text(); };
    return global == o.global && devices == o.devices && unused_devices == o.unused_devices && devices_removed == o.devices_removed &&
           allowed_added == o.allowed_added && allowed_removed == o.allowed_removed && destinations_added == o.destinations_added &&
           destinations_removed == o.destinations_removed &&
           std::equal(devices_added.begin(), devices_added.end(), o.devices_added.begin(), o.devices_added.end(), same_device);
}

std::vector<DeviceConfig> listed_devices(const Config& file, const Overrides& o) {
    std::vector<DeviceConfig> out = file.devices;
    drop_if(out, [&](const DeviceConfig& d) { return has(o.devices_removed, d.id); });
    for (const auto& d : o.devices_added) {
        if (!find(out, d.id) && out.size() < kMaxDevices) out.push_back(d);
    }
    return out;
}

Config apply_overrides(const Config& file, const Overrides& o) {
    Config c = file;
    apply(global_settings(), o.global, c);
    drop_if(c.osc.allowed_ips, [&](const std::string& ip) { return has(o.allowed_removed, ip); });
    for (const auto& ip : o.allowed_added) {
        if (!has(c.osc.allowed_ips, ip) && c.osc.allowed_ips.size() < kMaxAllowedIps) c.osc.allowed_ips.push_back(ip);
    }
    drop_if(c.destinations, [&](const DestinationConfig& d) { return has(o.destinations_removed, d.address.text()); });
    for (const auto& d : o.destinations_added) {
        if (!c.destination(d.address) && c.destinations.size() < kMaxDestinations) c.destinations.push_back(d);
    }
    c.devices = listed_devices(file, o);
    for (auto& d : c.devices) apply(device_settings(), values_for(o.devices, d.id), d);
    return c;
}

Overrides without_idle(Overrides o, const std::vector<const Config*>& files) {
    auto in_all = [&](auto&& is) { return std::all_of(files.begin(), files.end(), [&](const Config* f) { return is(*f); }); };
    auto in_none = [&](auto&& is) { return std::none_of(files.begin(), files.end(), [&](const Config* f) { return is(*f); }); };
    drop_equal(global_settings(), o.global, files);
    drop_if(o.devices_added, [&](const DeviceConfig& d) { return in_all([&](const Config& f) { return f.device(d.id) != nullptr; }); });
    drop_if(o.devices_removed, [&](const std::string& id) { return in_none([&](const Config& f) { return f.device(id) != nullptr; }); });
    drop_if(o.allowed_added, [&](const std::string& ip) { return in_all([&](const Config& f) { return has(f.osc.allowed_ips, ip); }); });
    drop_if(o.allowed_removed, [&](const std::string& ip) { return in_none([&](const Config& f) { return has(f.osc.allowed_ips, ip); }); });
    drop_if(o.destinations_removed, [&](const std::string& a) {
        const auto at = parse_address(a);
        return !at || in_none([&](const Config& f) { return f.destination(*at) != nullptr; });
    });
    // one the config file has too counts only in place of the file's own, and then only when it asks for something else
    std::vector<DestinationConfig> added;
    for (const auto& d : o.destinations_added) {
        const std::string at = d.address.text();
        const bool replaces = has(o.destinations_removed, at);
        const bool idle = in_all([&](const Config& f) {
            const DestinationConfig* in_file = f.destination(d.address);
            return in_file && (!replaces || *in_file == d);
        });
        if (!idle) added.push_back(d);
        else if (replaces) drop_if(o.destinations_removed, [&](const std::string& a) { return a == at; });
    }
    o.destinations_added = std::move(added);
    std::vector<std::vector<DeviceConfig>> listed;
    for (const Config* f : files) listed.push_back(listed_devices(*f, o));
    for (auto it = o.devices.begin(); it != o.devices.end();) {
        std::vector<const DeviceConfig*> as_listed;
        for (const auto& devices : listed) {
            if (const DeviceConfig* d = find(devices, it->first)) as_listed.push_back(d);
        }
        drop_equal(device_settings(), it->second, as_listed);
        it = it->second.empty() ? o.devices.erase(it) : std::next(it);
    }
    return o;
}

bool needs_restart(const Overrides& a, const Overrides& b) {
    Overrides x, y;
    for (const auto& s : global_settings()) {
        if (s.effect != Effect::restarts) continue;
        if (auto v = a.global.find(s.name); v != a.global.end()) x.global.insert(*v);
        if (auto v = b.global.find(s.name); v != b.global.end()) y.global.insert(*v);
    }
    x.devices_added = a.devices_added;
    x.devices_removed = a.devices_removed;
    y.devices_added = b.devices_added;
    y.devices_removed = b.devices_removed;
    return x != y;
}

std::vector<std::string> override_names(const Overrides& o) {
    std::vector<std::string> out;
    for (const auto& s : global_settings()) {
        if (o.global.count(s.name)) out.push_back(s.name);
    }
    if (!o.devices_added.empty() || !o.devices_removed.empty()) out.push_back("devices");
    if (!o.allowed_added.empty() || !o.allowed_removed.empty()) out.push_back("allowed_ips");
    if (!o.destinations_added.empty() || !o.destinations_removed.empty()) out.push_back("saved_destinations");
    for (const auto& [id, values] : o.devices) {
        for (const auto& s : device_settings()) {
            if (values.count(s.name)) out.push_back("device/" + id + "/" + s.name);
        }
    }
    return out;
}

bool forget_override(Overrides& o, const std::string& name) {
    const Overrides before = o;
    const std::vector<std::string> parts = split(name, '/');
    if (name == "devices") {
        o.devices_added.clear();
        o.devices_removed.clear();
    } else if (name == "allowed_ips") {
        o.allowed_added.clear();
        o.allowed_removed.clear();
    } else if (name == "saved_destinations") {
        o.destinations_added.clear();
        o.destinations_removed.clear();
    } else if (parts.size() == 1) {
        o.global.erase(name);
    } else if (parts.size() == 2 && parts[0] == "device") {
        o.devices.erase(parts[1]);
        o.unused_devices.erase(parts[1]);
    } else if (parts.size() == 3 && parts[0] == "device" && o.devices.count(parts[1])) {
        Values& values = o.devices[parts[1]];
        values.erase(parts[2]);
        if (values.empty()) o.devices.erase(parts[1]);
    }
    return o != before;
}

void note_file_values(const Overrides& before, const Overrides& after, const Config& file, FileValues& said) {
    note(global_settings(), before.global, after.global, &file, said.global);
    for (auto it = said.devices.begin(); it != said.devices.end();) {
        bool known = after.devices.count(it->first) || after.unused_devices.count(it->first);
        it = known ? std::next(it) : said.devices.erase(it);
    }
    for (const auto& [id, values] : after.devices) {
        Values& of_device = said.devices[id];
        note(device_settings(), values_for(before.devices, id), values, file.device(id), of_device);
        if (of_device.empty()) said.devices.erase(id);
    }
}

}
