#include "core/log.h"

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

namespace tto::log {

namespace {

std::atomic<int> g_min{int(Level::info)};
std::atomic<uint64_t> g_dropped{0};
std::atomic<bool> g_cut{false};

struct Out {
    int fd = 2;
    bool socket = false;
    bool journal = false;
};

bool is_journal(const struct stat& st) {
    const char* js = std::getenv("JOURNAL_STREAM");
    unsigned long long dev = 0, ino = 0;
    return js && std::sscanf(js, "%llu:%llu", &dev, &ino) == 2 && (unsigned long long)st.st_dev == dev && (unsigned long long)st.st_ino == ino;
}

// A stalled journal, a full pipe or a paused terminal must never stall the daemon: a line that cannot go out at once is
// dropped and counted. Not waiting is a flag of the open file, which a terminal or a pipe shares with other programs, so
// those are opened a second time for this one alone; a socket takes the flag with each call.
Out open_out() {
    Out o;
    struct stat st{};
    if (fstat(2, &st) != 0) return o;
    o.journal = is_journal(st);
    o.socket = S_ISSOCK(st.st_mode);
    if (S_ISFIFO(st.st_mode) || isatty(2)) {
        int fd = open("/proc/self/fd/2", O_WRONLY | O_NONBLOCK | O_NOCTTY | O_CLOEXEC);
        if (fd >= 0) o.fd = fd;
    }
    return o;
}

const Out& out() {
    static const Out o = open_out();
    return o;
}

ssize_t write_now(const char* data, size_t len) {
    const Out& o = out();
    if (o.socket) return ::send(o.fd, data, len, MSG_DONTWAIT | MSG_NOSIGNAL);
    if (o.fd == 2) {
        pollfd p{2, POLLOUT, 0};
        if (poll(&p, 1, 0) != 1 || !(p.revents & POLLOUT)) return -1;
    }
    return ::write(o.fd, data, len);
}

bool put(const char* line, size_t len) {
    if (g_cut.load(std::memory_order_relaxed)) {
        if (write_now("\n", 1) != 1) return false;
        g_cut.store(false, std::memory_order_relaxed);
    }
    ssize_t n = write_now(line, len);
    if (n > 0 && size_t(n) < len) g_cut.store(true, std::memory_order_relaxed);
    return n == ssize_t(len);
}

const char* level_name(Level l) {
    switch (l) {
    case Level::crit: return "CRIT";
    case Level::err: return "ERROR";
    case Level::warning: return "WARN";
    case Level::notice: return "NOTICE";
    case Level::info: return "INFO";
    case Level::debug: return "DEBUG";
    }
    return "?";
}

}

void set_min_level(Level level) { g_min.store(int(level), std::memory_order_relaxed); }

Level min_level() { return Level(g_min.load(std::memory_order_relaxed)); }

bool parse_level(const char* name, Level& out) {
    static const struct {
        const char* name;
        Level level;
    } table[] = {{"crit", Level::crit},     {"error", Level::err}, {"warning", Level::warning},
                 {"notice", Level::notice}, {"info", Level::info}, {"debug", Level::debug}};
    for (const auto& e : table) {
        if (std::strcmp(e.name, name) != 0) continue;
        out = e.level;
        return true;
    }
    return false;
}

void write(Level level, const char* fmt, ...) {
    if (int(level) > g_min.load(std::memory_order_relaxed)) return;
    char buf[1536];
    int n = 0;
    if (out().journal) {
        n = std::snprintf(buf, sizeof buf, "<%d>", int(level));
    } else {
        timespec ts{};
        clock_gettime(CLOCK_REALTIME, &ts);
        tm t{};
        localtime_r(&ts.tv_sec, &t);
        n = std::snprintf(buf, sizeof buf, "%04d-%02d-%02d %02d:%02d:%02d.%03ld %-6s ", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min,
                          t.tm_sec, ts.tv_nsec / 1000000, level_name(level));
    }
    if (n < 0) return;
    va_list ap;
    va_start(ap, fmt);
    int m = std::vsnprintf(buf + n, sizeof buf - size_t(n) - 1, fmt, ap);
    va_end(ap);
    if (m < 0) return;
    size_t len = std::min(sizeof buf - 2, size_t(n) + size_t(m));
    std::replace(buf + n, buf + len, '\n', ' ');
    buf[len++] = '\n';
    if (uint64_t dropped = g_dropped.exchange(0, std::memory_order_relaxed)) {
        char note[160];
        int k = std::snprintf(note, sizeof note, "%s%llu log lines were dropped because they could not be written in time\n", out().journal ? "<4>" : "",
                              (unsigned long long)dropped);
        if (!put(note, size_t(k))) g_dropped.fetch_add(dropped, std::memory_order_relaxed);
    }
    if (!put(buf, len)) g_dropped.fetch_add(1, std::memory_order_relaxed);
}

}
