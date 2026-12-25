#pragma once

#include "config/config.h"
#include "config/value.h"

#include <functional>
#include <map>
#include <string>
#include <vector>

namespace tto {

enum class Effect {
    live,
    turns_off,
    remaps,
    reopens,
    restarts,
};

template <typename T>
struct Setting {
    const char* name;
    Kind kind;
    Effect effect;
    std::function<Value(const T&)> get;
    std::function<void(T&, const Value&)> set;
    std::function<std::string(const Value&)> problem;
    size_t max_length;
    const char* older_name;
    const char* label;
    const char* help;
    std::vector<std::pair<const char*, const char*>> limits;
};

using DeviceSetting = Setting<DeviceConfig>;
using GlobalSetting = Setting<Config>;

const std::vector<DeviceSetting>& device_settings();
const std::vector<GlobalSetting>& global_settings();

using Values = std::map<std::string, Value>;

template <typename T>
const Setting<T>* find_setting(const std::vector<Setting<T>>& table, const std::string& name) {
    for (const auto& s : table) {
        if (name == s.name) return &s;
    }
    return nullptr;
}

template <typename T>
void apply(const std::vector<Setting<T>>& table, const Values& values, T& to) {
    for (const auto& s : table) {
        if (auto v = values.find(s.name); v != values.end()) s.set(to, v->second);
    }
}

bool is_flat_calibration(const Numbers& c);

bool differ(const DeviceConfig& a, const DeviceConfig& b);
bool differ(const DeviceConfig& a, const DeviceConfig& b, Effect effect);

}
