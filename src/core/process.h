#pragma once

#include "core/clock.h"
#include "core/result.h"

#include <csignal>
#include <string>
#include <vector>

namespace tto {

// opens /dev/null for each of stdin, stdout and stderr that is closed, or the next file opened would get its number and
// receive the log
void hold_standard_files();

sigset_t stop_signals();
const char* stop_signal_name(int signo);

void set_thread_name(const char* name);

void sd_notify_msg(const char* msg, bool may_wait = false);
bool sd_watchdog_enabled();

std::string self_exe_path();
std::string env_text(const char* name);

struct ProgramRun {
    int code = -1;
    std::string out;
};
Result<ProgramRun> run_program(const std::string& exe, const std::vector<std::string>& args, Nanos max);

std::string errno_str(int e);
std::string errno_str();

}
