#include "config/settings_file.h"
#include "config/start_config.h"
#include "control/server.h"
#include "control/wire.h"
#include "core/log.h"
#include "core/process.h"
#include "core/start_guard.h"
#include "tools/command_line.h"
#include "tools/tools.h"

#include "tto_version.h"

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <ctime>
#include <exception>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

using namespace tto;

bool wait_after_short_runs(int short_runs, const sigset_t& stop) {
    const Nanos hold = start_hold(short_runs);
    if (!hold) return true;
    const long long secs = (long long)(hold / kSec);
    TTO_WARN("touch-to-osc stopped within a minute of starting %d times in a row; it waits %lld s before it starts this time, so that a fault "
             "that keeps coming back does not fill the journal (sudo systemctl restart touch-to-osc starts it at once)",
             short_runs, secs);
    sd_notify_msg(("EXTEND_TIMEOUT_USEC=" + std::to_string((secs + 15) * 1000000)).c_str());
    sd_notify_msg(
        ("STATUS=waiting " + std::to_string(secs) + " s before starting: it stopped within a minute of its last " + std::to_string(short_runs) + " starts")
            .c_str());
    const Nanos until = monotonic_ns() + hold;
    for (Nanos left = hold; left > 0; left = until - monotonic_ns()) {
        const timespec ts{time_t(left / kSec), long(left % kSec)};
        const int sig = sigtimedwait(&stop, nullptr, &ts);
        if (sig > 0) {
            TTO_NOTICE("stopping on %s", stop_signal_name(sig));
            return false;
        }
        if (errno != EINTR) break;
    }
    sd_notify_msg("STATUS=");
    return true;
}

// The same process starts again, so systemd goes on watching the same PID; a newly installed program takes over. The stop signals stay
// blocked: one that comes about now waits for the next run, which stops as it should.
int start_again(const std::string& exe, char** argv) {
    execv(exe.c_str(), argv);
    TTO_CRIT("restarting failed: cannot run %s again (%s)", exe.c_str(), errno_str().c_str());
    return 4;
}

int run_service(const std::string& path, char** argv) {
    // before anything replaces the file it was started from
    const std::string exe = self_exe_path();
    // every thread inherits the mask it was started with: a stop signal must only ever reach the server's signalfd
    const sigset_t stop = stop_signals();
    pthread_sigmask(SIG_BLOCK, &stop, nullptr);
    std::signal(SIGUSR1, SIG_IGN);
    std::signal(SIGUSR2, SIG_IGN);
    // whoever started it may have set this to be ignored, and then the program run before a restart cannot be waited for
    std::signal(SIGCHLD, SIG_DFL);
    // before anything that can fail is tried: whatever ends this run badly, the next start knows of it
    StartGuard guard(runtime_dir_from_env());
    if (!wait_after_short_runs(guard.begin(boottime_ns()), stop)) {
        guard.clear();
        return 0;
    }
    StartConfig start = load_start_config(path);
    if (!start.config) {
        TTO_CRIT("config refused: %s", start.refused.c_str());
        // the service is not started again after this exit, and the next start is by hand, after an edit
        guard.clear();
        return 2;
    }
    SavedSettings saved = load_settings(*start.config, start.problem.empty());
    int rc = 0;
    {
        Server server({std::move(*start.config), std::move(saved), path, std::move(start.text), std::move(start.problem), exe, guard, SysPaths()});
        rc = server.run();
    }
    // a stop that was asked for is not a fault: the next start does not wait
    if (rc == 0 || rc == kRestartExit) guard.clear();
    return rc == kRestartExit ? start_again(exe, argv) : rc;
}

int run(const std::vector<std::string>& args, char** argv) {
    const auto line = read_command_line(args);
    if (!line) {
        std::fprintf(stderr, "%s\n", line.error().c_str());
        print_usage(stderr);
        return 1;
    }
    switch (line->mode) {
    case CommandLine::Mode::help: print_usage(stdout); return 0;
    case CommandLine::Mode::version: std::printf("touch-to-osc %s (osc_api %d)\n", TTO_VERSION, kOscApi); return 0;
    case CommandLine::Mode::check_config: return check_config(line->config);
    case CommandLine::Mode::list: return list_screens(*line, SysPaths());
    case CommandLine::Mode::dump: return dump_touches(*line, SysPaths());
    case CommandLine::Mode::status: return show_status(*line);
    case CommandLine::Mode::send: return send_words(*line);
    case CommandLine::Mode::run: return run_service(line->config, argv);
    }
    return 4;
}

}

int main(int argc, char** argv) {
    hold_standard_files();
    try {
        return run(std::vector<std::string>(argv + 1, argv + argc), argv);
    } catch (const std::exception& e) {
        TTO_CRIT("internal error: %s", e.what());
    } catch (...) {
        TTO_CRIT("internal error");
    }
    return 4;
}
