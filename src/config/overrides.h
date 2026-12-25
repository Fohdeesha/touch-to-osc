#pragma once

#include "config/config.h"
#include "config/setting.h"

#include <map>
#include <string>
#include <vector>

namespace tto {

struct Overrides {
    Values global;
    std::map<std::string, Values> devices;
    // kept, since the id may come back with the next edit of the config file
    std::map<std::string, Values> unused_devices;
    std::vector<DeviceConfig> devices_added;
    std::vector<std::string> devices_removed;
    std::vector<std::string> allowed_added;
    std::vector<std::string> allowed_removed;
    std::vector<DestinationConfig> destinations_added;
    std::vector<std::string> destinations_removed;

    bool empty() const;
    bool operator==(const Overrides& o) const;
    bool operator!=(const Overrides& o) const { return !(*this == o); }
};

// what the config file said of a setting when it was saved over OSC: once the file says something else, the file wins
struct FileValues {
    Values global;
    std::map<std::string, Values> devices;

    bool empty() const { return global.empty() && devices.empty(); }
    bool operator==(const FileValues& o) const { return global == o.global && devices == o.devices; }
};

Config apply_overrides(const Config& file, const Overrides& o);
std::vector<DeviceConfig> listed_devices(const Config& file, const Overrides& o);
// Of several states of the config file, what changes something in one of them stays.
Overrides without_idle(Overrides o, const std::vector<const Config*>& files);
bool needs_restart(const Overrides& a, const Overrides& b);

std::vector<std::string> override_names(const Overrides& o);
bool forget_override(Overrides& o, const std::string& name);

void note_file_values(const Overrides& before, const Overrides& after, const Config& file, FileValues& said);

}
