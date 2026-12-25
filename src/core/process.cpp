#include "core/process.h"

#include "core/fd.h"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace tto {

namespace {

constexpr size_t kProgramOutput = 4096;

struct SpawnSetup {
    posix_spawn_file_actions_t files;
    posix_spawnattr_t attr;

    explicit SpawnSetup(int out) {
        posix_spawn_file_actions_init(&files);
        posix_spawn_file_actions_adddup2(&files, out, 1);
        posix_spawn_file_actions_adddup2(&files, out, 2);
        posix_spawnattr_init(&attr);
        sigset_t none, usual;
        sigemptyset(&none);
        sigemptyset(&usual);
        for (int s : {SIGPIPE, SIGUSR1, SIGUSR2}) sigaddset(&usual, s);
        posix_spawnattr_setsigmask(&attr, &none);
        posix_spawnattr_setsigdefault(&attr, &usual);
        posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
    }
    ~SpawnSetup() {
        posix_spawn_file_actions_destroy(&files);
        posix_spawnattr_destroy(&attr);
    }
    SpawnSetup(const SpawnSetup&) = delete;
    SpawnSetup& operator=(const SpawnSetup&) = delete;
};

void collect(int fd, std::string& out, Nanos until) {
    for (;;) {
        Nanos left = until - monotonic_ns();
        pollfd p{fd, POLLIN, 0};
        int r = left > 0 ? poll(&p, 1, int(left / kMs) + 1) : 0;
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return;
        char buf[512];
        ssize_t n = read(fd, buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return;
        out.append(buf, std::min(size_t(n), kProgramOutput - std::min(kProgramOutput, out.size())));
    }
}

}

void hold_standard_files() {
    for (int fd = 0; fd <= 2; ++fd) {
        if (fcntl(fd, F_GETFD) != -1 || errno != EBADF) continue;
        int opened = open("/dev/null", O_RDWR);
        if (opened > 2) close(opened);
    }
}

std::string errno_str(int e) {
    char buf[128] = {};
    // the GNU strerror_r, which returns the text and may leave buf alone
    return std::string(strerror_r(e, buf, sizeof buf));
}

std::string errno_str() { return errno_str(errno); }

sigset_t stop_signals() {
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGTERM);
    // a blocked signal is delivered even when it is set to be ignored: what nohup or a shell had ignored stays out
    for (int sig : {SIGINT, SIGHUP, SIGQUIT}) {
        struct sigaction now{};
        if (sigaction(sig, nullptr, &now) == 0 && now.sa_handler == SIG_IGN) continue;
        sigaddset(&set, sig);
    }
    return set;
}

const char* stop_signal_name(int signo) {
    switch (signo) {
    case SIGINT: return "SIGINT";
    case SIGHUP: return "SIGHUP";
    case SIGQUIT: return "SIGQUIT";
    default: return "SIGTERM";
    }
}

void set_thread_name(const char* name) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "%s", name);
    prctl(PR_SET_NAME, buf, 0, 0, 0);
}

void sd_notify_msg(const char* msg, bool may_wait) {
    std::string path = env_text("NOTIFY_SOCKET");
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (path.empty() || path.size() >= sizeof addr.sun_path) return;
    std::memcpy(addr.sun_path, path.data(), path.size());
    if (addr.sun_path[0] == '@') addr.sun_path[0] = '\0';
    UniqueFd fd(socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0));
    if (!fd) return;
    socklen_t len = socklen_t(offsetof(sockaddr_un, sun_path) + path.size());
    ssize_t ignored = sendto(fd.get(), msg, std::strlen(msg), MSG_NOSIGNAL | (may_wait ? 0 : MSG_DONTWAIT), reinterpret_cast<sockaddr*>(&addr), len);
    (void)ignored;
}

bool sd_watchdog_enabled() { return std::atoll(env_text("WATCHDOG_USEC").c_str()) > 0; }

std::string self_exe_path() {
    char buf[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n <= 0) return {};
    return std::string(buf, size_t(n));
}

std::string env_text(const char* name) {
    const char* v = std::getenv(name);
    return v ? std::string(v) : std::string();
}

Result<ProgramRun> run_program(const std::string& exe, const std::vector<std::string>& args, Nanos max) {
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) != 0) return err(errno_str());
    UniqueFd rd(fds[0]), wr(fds[1]);
    std::vector<char*> argv{const_cast<char*>(exe.c_str())};
    for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    pid_t pid = 0;
    {
        SpawnSetup s(wr.get());
        if (int e = posix_spawn(&pid, exe.c_str(), &s.files, &s.attr, argv.data(), environ)) return err("it cannot be run (" + errno_str(e) + ")");
    }
    wr.reset();
    const Nanos until = monotonic_ns() + max;
    ProgramRun run;
    collect(rd.get(), run.out, until);
    for (;;) {
        int status = 0;
        pid_t got = waitpid(pid, &status, WNOHANG);
        if (got == pid) {
            if (WIFEXITED(status)) run.code = WEXITSTATUS(status);
            return run;
        }
        if (got < 0 && errno != EINTR) return err("how it ended cannot be read (" + errno_str() + ")");
        if (monotonic_ns() >= until) {
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            return err("it did not finish in time");
        }
        usleep(2000);
    }
}

}
