#include "control/events.h"

#include "core/text.h"

namespace tto {

void Events::say(const std::string& cause, log::Level level, const std::string& kind, const std::string& text, const std::string& device) {
    Cause& c = causes_[cause];
    c.kind = kind;
    c.device = device;
    c.level = level;
    const Nanos now = monotonic_ns();
    if (!c.events.take(now)) {
        ++c.held_back;
        return;
    }
    log_line(c, level, kind + ": " + text, now);
    send(kind, text, level, device);
}

void Events::log_line(Cause& c, log::Level level, const std::string& line, Nanos now) {
    if (!c.lines.take(now)) return;
    if (uint64_t left_out = c.lines.take_skipped())
        log::write(level, "%s (%llu more \"%s\" lines before this one were left out of the log: while they keep coming, one a minute is logged)", line.c_str(),
                   (unsigned long long)left_out, c.kind.c_str());
    else log::write(level, "%s", line.c_str());
}

void Events::send(const std::string& kind, const std::string& text, log::Level level, const std::string& device) {
    const char* severity = level <= log::Level::err ? "error" : level == log::Level::warning ? "warning" : "notice";
    receivers_.tell({address_, {kind, text, std::string(severity), device}});
}

void Events::report_held_back(Nanos now) {
    for (auto& [cause, c] : causes_) {
        if (!c.held_back || c.events.wait(now) > 0) continue;
        c.events.take(now);
        const std::string text = counted(c.held_back, "more \"" + c.kind + "\" event") + " (" + cause + ") came too fast to report one by one";
        c.held_back = 0;
        log_line(c, log::Level::warning, text, now);
        send(c.kind, text, c.level, c.device);
    }
}

}
