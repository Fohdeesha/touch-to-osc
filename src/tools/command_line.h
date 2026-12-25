#pragma once

#include "core/result.h"

#include <cstdio>
#include <optional>
#include <string>
#include <vector>

namespace tto {

struct CommandLine {
    enum class Mode { run, check_config, list, dump, status, send, version, help };
    Mode mode = Mode::run;
    std::string config = "/etc/touch-to-osc/touch-to-osc.toml";
    bool config_given = false;
    bool all = false;
    std::optional<int> touch_seconds;
    std::string device;
    std::vector<std::string> words;
};

// refuses whatever is not certain to be what was meant: a start with a typing mistake must not become another daemon
Result<CommandLine> read_command_line(const std::vector<std::string>& args);
void print_usage(FILE* to);

}
