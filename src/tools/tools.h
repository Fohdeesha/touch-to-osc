#pragma once

#include "config/config.h"
#include "input/probe.h"
#include "tools/command_line.h"

#include <string>
#include <vector>

namespace tto {

int check_config(const std::string& path);
int list_screens(const CommandLine& line, const SysPaths& paths);
int wait_for_a_touch(const Config* config, const SysPaths& paths, int seconds);
int dump_touches(const CommandLine& line, const SysPaths& paths);
int show_status(const CommandLine& line);
int send_words(const CommandLine& line);

std::vector<const NodeInfo*> screens_for(const Config& config, const std::vector<NodeInfo>& nodes);
std::string block_for(const NodeInfo& n, const Config* config, const std::string& indent);
std::string open_problem(int error);

}
