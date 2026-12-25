#include "control/describe.h"

#include "config/setting.h"
#include "core/text.h"

#include <cstdio>
#include <type_traits>

namespace tto {

namespace {

std::string json(const std::string& s) {
    std::string out = "\"";
    for (unsigned char c : s) {
        if (c >= 0x20 && c < 0x7f) {
            if (c == '"' || c == '\\') out += '\\';
            out += char(c);
        } else {
            char b[8];
            std::snprintf(b, sizeof b, "\\u%04x", c);
            out += b;
        }
    }
    return out + "\"";
}

std::string json(double v) {
    char b[32];
    std::snprintf(b, sizeof b, "%.10g", v);
    return b;
}

template <typename List>
std::string json_list(const List& all) {
    return "[" + joined(all, [](const auto& x) { return json(x); }, ",") + "]";
}

std::string json(const Value& v) {
    return v.visit([](const auto& x) -> std::string {
        using T = std::decay_t<decltype(x)>;
        if constexpr (std::is_same_v<T, bool>) return x ? "1" : "0";
        else if constexpr (std::is_same_v<T, int64_t>) return std::to_string(x);
        else if constexpr (std::is_same_v<T, Numbers>) return json_list(x);
        else return json(x);
    });
}

class Item {
public:
    Item& raw(const char* key, const std::string& value) {
        text_ += (text_.empty() ? "{" : ",") + json(std::string(key)) + ":" + value;
        return *this;
    }
    Item& add(const char* key, const std::string& value) { return raw(key, json(value)); }
    std::string text() const { return text_ + "}"; }

private:
    std::string text_;
};

const char* type_name(Kind k) {
    switch (k) {
    case Kind::flag: return "flag";
    case Kind::whole: return "int";
    case Kind::number: return "float";
    case Kind::numbers: return "floats";
    case Kind::text: return "text";
    }
    return "";
}

const char* effect_name(Effect e) {
    switch (e) {
    case Effect::live: return "live";
    case Effect::turns_off:
    case Effect::remaps: return "cancels";
    case Effect::reopens: return "reopens";
    case Effect::restarts: return "restart";
    }
    return "";
}

const char* source_name(bool saved) { return saved ? "saved" : "config"; }

Item begin(const char* kind, const std::string& address, const std::string& device, const char* label) {
    Item i;
    i.add("kind", kind).add("address", address);
    if (!device.empty()) i.add("device", device);
    i.add("label", label);
    return i;
}

template <typename T>
std::string setting(const Setting<T>& s, const std::string& under, const std::string& device, const T& now, const T& file, const Values& saved) {
    Item i = begin("setting", under + s.name, device, s.label);
    i.add("type", type_name(s.kind)).add("effect", effect_name(s.effect)).add("help", s.help);
    bool listed = false;
    for (const auto& [key, value] : s.limits) {
        listed = listed || std::string(key) == "values";
        i.raw(key, value);
    }
    if (s.kind == Kind::text && !listed) i.raw("max_length", std::to_string(s.max_length));
    i.raw("value", json(s.get(now))).raw("config", json(s.get(file))).add("source", source_name(saved.count(s.name) > 0));
    return i.text();
}

std::string list(const char* address, const char* label, const char* help, const std::vector<std::string>& now, const std::vector<std::string>& file,
                 bool saved) {
    Item i = begin("setting", address, "", label);
    i.add("type", "list").add("effect", "live").add("help", help).raw("value", json_list(now)).raw("config", json_list(file)).add("source", source_name(saved));
    return i.text();
}

std::vector<std::string> texts(const std::vector<DestinationConfig>& all) {
    std::vector<std::string> out;
    for (const auto& d : all) out.push_back(d.text());
    return out;
}

std::string parameter(const Commands::Parameter& p) {
    Item i;
    i.add("name", p.name).add("type", p.type);
    if (p.range) i.raw("range", p.range);
    return i.text();
}

std::string action(const Commands::Command& c, const Commands& commands, const std::string& address, const std::string& device, size_t screen) {
    Item i = begin("action", address, device, c.label);
    i.raw("args", "[" + joined(c.parameters, parameter, ",") + "]");
    if (c.confirm) i.add("confirm", c.confirm(commands, screen));
    i.add("help", c.help);
    return i.text();
}

}

std::vector<std::string> describe_items(const SettingsStore& settings, const Commands& commands) {
    const Config &now = settings.now(), &file = settings.file();
    const Overrides& over = settings.overrides();
    const std::string any_device = "device/*/";
    std::vector<std::string> out;
    for (size_t k = 0; k < now.devices.size(); ++k) {
        const DeviceConfig& d = now.devices[k];
        const DeviceConfig listed = settings.as_listed(d.id);
        const auto saved = over.devices.find(d.id);
        const std::string under = "device/" + d.id + "/";
        out.push_back(Item().add("kind", "device").add("id", d.id).add("label", d.label).add("source", source_name(!file.device(d.id))).text());
        for (const auto& s : device_settings()) out.push_back(setting(s, under, d.id, d, listed, saved == over.devices.end() ? Values() : saved->second));
        for (const auto& c : Commands::table()) {
            if (c.label && starts_with(c.address, any_device)) out.push_back(action(c, commands, under + (c.address + any_device.size()), d.id, k));
        }
    }
    for (const auto& s : global_settings()) out.push_back(setting(s, "", "", now, file, over.global));
    out.push_back(list("allowed_ips", "Allowed hosts", "The hosts that may subscribe and send commands.", now.osc.allowed_ips, file.osc.allowed_ips,
                       !over.allowed_added.empty() || !over.allowed_removed.empty()));
    out.push_back(list("saved_destinations", "Saved destinations", "Receivers that get everything without subscribing.", texts(now.destinations),
                       texts(file.destinations), !over.destinations_added.empty() || !over.destinations_removed.empty()));
    for (const auto& c : Commands::table()) {
        if (c.label && !starts_with(c.address, any_device)) out.push_back(action(c, commands, c.address, "", 0));
    }
    return out;
}

}
