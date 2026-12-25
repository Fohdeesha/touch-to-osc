#include "config/overrides.h"
#include "config/settings_file.h"
#include "config/start_config.h"
#include "control/restarter.h"
#include "core/text.h"
#include "tools/tools.h"

#include <cstdio>

namespace tto {

int check_config(const std::string& path) {
    const StartConfig start = load_start_config(path);
    if (!start.refused.empty()) {
        std::fprintf(stderr, "%s\n", start.refused.c_str());
        if (start.config) std::fprintf(stderr, "until it is fixed, touch-to-osc runs on the copy of it that last worked\n");
        return 2;
    }
    const Config& c = *start.config;
    std::printf("%s is good: %s, %s, OSC on %s\n", path.c_str(), counted(c.devices.size(), "device").c_str(),
                counted(c.destinations.size(), "saved destination").c_str(), c.osc.listen.text().c_str());
    for (const auto& w : config_warnings(c)) std::printf("warning: %s\n", w.c_str());
    const std::string& file = c.paths.settings;
    const SavedSettings saved = load_settings(c);
    for (const auto& n : saved.notes) std::printf("%s\n", n.c_str());
    if (saved.no_permission) {
        std::printf("the saved settings in %s can only be read by root: run it with sudo to check them too\n", file.c_str());
        return 0;
    }
    if (!saved.problem.empty()) {
        std::fprintf(stderr, "%s\n", saved.problem.c_str());
        return kCheckSettingsRefused;
    }
    if (file.empty()) std::printf("settings changed over OSC are kept until a restart (paths.settings is empty)\n");
    else if (saved.overrides.empty()) std::printf("no saved settings in %s\n", file.c_str());
    else std::printf("%s is good and wins over the config for: %s\n", file.c_str(), joined(override_names(saved.overrides)).c_str());
    return 0;
}

}
