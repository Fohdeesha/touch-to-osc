#pragma once

#include "config/overrides.h"
#include "core/result.h"

#include <string>
#include <vector>

namespace tto {

struct SavedSettings {
    Overrides overrides;
    FileValues file_said;
    std::vector<std::string> notes;
    std::string problem;
    bool file_exists = false;
    bool no_permission = false;
    bool refused = false;
    bool rewrite = false;
};

std::string settings_text(const Overrides& o, const FileValues& said, const std::string& config_path);
// `file_wins`: a value the config file has changed since counts, as at every start but one on the copy of an older config
Result<SavedSettings> parse_settings(const std::string& text, const std::string& source, const Config& file, bool file_wins = true);
// reads only: nothing is renamed or written
SavedSettings load_settings(const Config& file, bool file_wins = true);
void set_aside(const std::string& path, SavedSettings& s);

template <typename T>
Value normal(const Setting<T>& s, T on, const Value& v) {
    s.set(on, v);
    return s.get(on);
}

}
