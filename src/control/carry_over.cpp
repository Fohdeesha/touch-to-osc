#include "control/carry_over.h"

#include "config/config.h"
#include "core/process.h"
#include "core/text.h"

#include <cstdio>
#include <cstdlib>

namespace tto {

namespace {

constexpr const char* kLeases = "TTO_LEASES";
constexpr const char* kRestarts = "TTO_RESTARTS";
constexpr const char* kRequest = "TTO_RESTARTED_BY";

template <typename Bytes>
std::string hex(const Bytes& bytes) {
    std::string out;
    char b[3];
    for (auto c : bytes) {
        std::snprintf(b, sizeof b, "%02x", unsigned(uint8_t(c)));
        out += b;
    }
    return out;
}

std::string unhex(const std::string& s) {
    std::string out;
    for (size_t i = 0; i + 1 < s.size(); i += 2) out += char(std::strtoul(s.substr(i, 2).c_str(), nullptr, 16));
    return out;
}

std::optional<long long> number(const std::string& s, long long lo, long long hi) {
    char* end = nullptr;
    long long v = std::strtoll(s.c_str(), &end, 10);
    return !s.empty() && *end == '\0' && v >= lo && v <= hi ? std::optional<long long>(v) : std::nullopt;
}

std::string taken(const char* name) {
    std::string v = env_text(name);
    unsetenv(name);
    return v;
}

// "ip:port:seconds", and since 0.9 ":" with a letter for each thing it wants
std::optional<CarryOver::Held> lease_of(const std::string& s) {
    const auto p = split(s, ':');
    if (p.size() < 3) return std::nullopt;
    auto to = parse_address(p[0] + ":" + p[1]);
    auto seconds = number(p[2], 1, 60);
    if (!to || !seconds) return std::nullopt;
    CarryOver::Held h{*to, int(*seconds), Wants()};
    if (p.size() > 3) {
        auto says = [&](char c) { return p[3].find(c) != std::string::npos; };
        h.wants = Wants{says('t'), says('s'), says('p')};
        if (!h.wants.touches && !h.wants.status) return std::nullopt;
    }
    return h;
}

}

void CarryOver::put() const {
    const std::string held = joined(
        leases,
        [](const Held& h) {
            return h.to.text() + ":" + std::to_string(h.seconds) + ":" + (h.wants.touches ? "t" : "") + (h.wants.status ? "s" : "") +
                   (h.wants.plain ? "p" : "");
        },
        ";");
    if (!held.empty()) setenv(kLeases, held.c_str(), 1);
    if (restarts.at) setenv(kRestarts, (std::to_string((long long)(restarts.tokens * 1000.0)) + ":" + std::to_string(restarts.at)).c_str(), 1);
    if (request)
        setenv(kRequest, (request->from.text() + ":" + std::to_string(request->seq) + ":" + hex(request->command) + ":" + hex(request->note)).c_str(), 1);
}

CarryOver CarryOver::take(Nanos now) {
    CarryOver c;
    for (const auto& one : split(taken(kLeases), ';')) {
        if (auto h = lease_of(one); h && c.leases.size() < kMaxLeases) c.leases.push_back(*h);
    }
    const auto budget = split(taken(kRestarts), ':');
    if (budget.size() == 2) {
        auto tokens = number(budget[0], -1000, 1000000), at = number(budget[1], 1, now);
        if (tokens && at) c.restarts = {double(*tokens) / 1000.0, *at};
    }
    const auto r = split(taken(kRequest), ':');
    if (r.size() < 4) return c;
    auto from = parse_address(r[0] + ":" + r[1]);
    auto seq = number(r[2], INT32_MIN, INT32_MAX);
    if (!from || !seq) return c;
    const std::string command = unhex(r[3]), note = r.size() > 4 ? unhex(r[4]) : std::string();
    c.request = Request{*from, int32_t(*seq), {command.begin(), command.end()}, text_problem(note, 320).empty() ? note : std::string()};
    return c;
}

}
