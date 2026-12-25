#include "config/settings_file.h"
#include "config/start_config.h"
#include "core/clock.h"
#include "core/fd.h"
#include "core/net.h"
#include "core/process.h"
#include "core/text.h"
#include "osc/osc.h"
#include "tools/tools.h"

#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <poll.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <unistd.h>

namespace tto {

namespace {

constexpr int kNoAnswer = 6;
constexpr Nanos kFirstAnswer = 2 * kSec;
constexpr Nanos kQuietAfter = 300 * kMs;
constexpr Nanos kResendEvery = 250 * kMs;

using Args = std::vector<osc::Arg>;

std::string text(const osc::Arg& a) {
    if (auto i = std::get_if<int32_t>(&a)) return std::to_string(*i);
    if (auto h = std::get_if<int64_t>(&a)) return std::to_string(*h);
    if (auto f = std::get_if<float>(&a)) return number_text(double(*f));
    if (auto d = std::get_if<double>(&a)) return number_text(*d);
    return std::get<std::string>(a);
}

std::string texts(const Args& args) { return joined(args, text); }

osc::Arg word_arg(const std::string& w) {
    if (starts_with(w, "s:")) return w.substr(2);
    char* end = nullptr;
    errno = 0;
    const long long whole = std::strtoll(w.c_str(), &end, 10);
    if (!w.empty() && *end == 0 && errno == 0 && whole >= INT32_MIN && whole <= INT32_MAX) return int32_t(whole);
    const double number = std::strtod(w.c_str(), &end);
    // not as a float: that is what the setting would be saved as, digits and all
    if (!w.empty() && *end == 0 && std::isfinite(number)) return number;
    return w;
}

class Service {
public:
    explicit Service(const CommandLine& line) {
        const StartConfig start = load_start_config(line.config);
        Config c;
        if (start.config) {
            const SavedSettings saved = load_settings(*start.config, start.problem.empty());
            c = apply_overrides(*start.config, saved.overrides);
            if (saved.no_permission)
                if_silent_ = "the saved settings in " + c.paths.settings +
                             " can only be read by root: if the listen address or the prefix was changed over OSC, run this with sudo";
        } else {
            std::fprintf(stderr, "(%s; asking touch-to-osc on 127.0.0.1:%d)\n", start.refused.c_str(), c.osc.listen.port);
        }
        at_ = c.osc.listen;
        if (at_.ip == "0.0.0.0") at_.ip = "127.0.0.1";
        prefix_ = c.osc.prefix;
    }

    std::string address(const std::string& rest) const { return prefix_ + "/" + rest; }

    bool open() {
        // not connected to the service: that answers from another port than the one it listens on
        fd_.reset(socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0));
        to_ = to_sockaddr(at_);
        const sockaddr_in me = to_sockaddr({at_.ip == "127.0.0.1" ? "127.0.0.1" : "0.0.0.0", 0});
        if (fd_ && bind(fd_.get(), reinterpret_cast<const sockaddr*>(&me), sizeof me) == 0) return true;
        std::fprintf(stderr, "cannot open a UDP port to listen for the answer: %s\n", errno_str().c_str());
        return false;
    }

    void send(const osc::Message& m) const {
        const auto bytes = osc::encode(m);
        sendto(fd_.get(), bytes.data(), bytes.size(), 0, reinterpret_cast<const sockaddr*>(&to_), sizeof to_);
    }

    std::vector<osc::Message> next(Nanos until) const {
        std::vector<uint8_t> buffer(65536);
        for (Nanos left = until - monotonic_ns(); left > 0; left = until - monotonic_ns()) {
            pollfd p{fd_.get(), POLLIN, 0};
            if (poll(&p, 1, int(left / kMs) + 1) <= 0) continue;
            sockaddr_in from{};
            socklen_t len = sizeof from;
            const ssize_t n = recvfrom(fd_.get(), buffer.data(), buffer.size(), 0, reinterpret_cast<sockaddr*>(&from), &len);
            if (n <= 0 || from.sin_addr.s_addr != to_.sin_addr.s_addr) continue;
            osc::Packet got = osc::decode(buffer.data(), size_t(n));
            if (!got.messages.empty()) return std::move(got.messages);
        }
        return {};
    }

    int silent() const {
        std::fprintf(stderr, "no answer from touch-to-osc on %s: is it running (systemctl status touch-to-osc), and is this machine in osc.allowed_ips?\n",
                     at_.text().c_str());
        if (!if_silent_.empty()) std::fprintf(stderr, "%s\n", if_silent_.c_str());
        return kNoAnswer;
    }

private:
    Address at_;
    std::string prefix_;
    std::string if_silent_;
    UniqueFd fd_;
    sockaddr_in to_{};
};

struct Said {
    std::map<std::string, Args> parts;

    std::string one(const std::string& address) const {
        auto p = parts.find(address);
        return p == parts.end() ? "?" : texts(p->second);
    }
    const Args& all(const std::string& address) const {
        static const Args none;
        auto p = parts.find(address);
        return p == parts.end() ? none : p->second;
    }
};

void print_status(const Said& s) {
    auto one = [&](const std::string& address) { return s.one(address); };
    std::printf("touch-to-osc %s (osc_api %s), run %s, on %s, config %s\n", one("version").c_str(), one("osc_api").c_str(), one("run").c_str(),
                one("host").c_str(), one("config").c_str());
    std::printf("health: %s\n", one("health").c_str());
    for (const auto& r : s.all("reasons")) std::printf("  - %s\n", text(r).c_str());
    if (!s.all("overrides").empty()) std::printf("saved over OSC (these win over the config file): %s\n", one("overrides").c_str());
    std::printf("commands and subscriptions from: %s\n", one("allowed_ips").c_str());
    if (!s.all("subscribers").empty()) std::printf("subscribers: %s\n", one("subscribers").c_str());
    for (const auto& u : s.all("unused_screens")) std::printf("a touchscreen no device reads (port, usb id, name): %s\n", text(u).c_str());
    for (const auto& id : s.all("devices")) {
        auto of = [&](const char* what) { return s.one("device/" + text(id) + "/" + what); };
        std::printf("\n%s (%s): %s%s\n", text(id).c_str(), of("label").c_str(), of("state").c_str(), of("enabled") == "0" ? ", turned off" : "");
        if (const std::string reason = of("reason"); !reason.empty() && reason != "?") std::printf("  %s\n", reason.c_str());
        if (of("connected") == "1") {
            const std::string port = of("port");
            std::printf("  reading %s (usb %s)%s, %s contact%s down\n", of("name").c_str(), of("usb").c_str(), port.empty() ? "" : (" on port " + port).c_str(),
                        of("contacts").c_str(), of("contacts") == "1" ? "" : "s");
        }
        std::printf("  matches usb \"%s\", serial \"%s\", port \"%s\"; rotation %s, mirror \"%s\", silence %s ms\n", of("match_usb").c_str(),
                    of("match_serial").c_str(), of("match_port").c_str(), of("rotation").c_str(), of("mirror").c_str(), of("silence_ms").c_str());
    }
}

}

int show_status(const CommandLine& line) {
    Service service(line);
    if (!service.open()) return kNoAnswer;
    Said got;
    std::string refused;
    // it is refused to a host that asks more than a few times a second, as when an app on this machine does at the same moment
    for (int tries = 0; tries < 4 && got.parts.empty(); ++tries) {
        if (tries) usleep(unsigned(kResendEvery / kUs));
        const std::string ask = service.address("status/send");
        service.send({ask, {}});
        std::string why;
        Nanos until = monotonic_ns() + (tries ? kQuietAfter : kFirstAnswer);
        for (auto msgs = service.next(until); !msgs.empty() && why.empty(); msgs = service.next(until)) {
            for (auto& m : msgs) {
                if (m.address == service.address("error")) {
                    if (m.args.size() == 2 && text(m.args[0]) == ask) why = text(m.args[1]);
                } else if (starts_with(m.address, service.address(""))) {
                    got.parts[m.address.substr(service.address("").size())] = std::move(m.args);
                }
            }
            until = monotonic_ns() + kQuietAfter;
        }
        if (!why.empty()) refused = why;
        else if (got.parts.empty()) break;
    }
    if (!got.parts.empty()) {
        print_status(got);
        return 0;
    }
    if (refused.empty()) return service.silent();
    std::fprintf(stderr, "touch-to-osc refused: %s\n", refused.c_str());
    return kNoAnswer;
}

int send_words(const CommandLine& line) {
    if (line.words.empty() || line.words[0].empty()) {
        std::fprintf(stderr, "--send needs an address, such as: touch-to-osc --send device/screen/rotation 90\n");
        return 1;
    }
    Service service(line);
    if (!service.open()) return kNoAnswer;
    int32_t seq = 0;
    while (seq == 0) {
        if (getrandom(&seq, sizeof seq, 0) != sizeof seq) seq = int32_t(monotonic_ns() | 1);
    }
    osc::Message request{service.address("request"), {seq, line.words[0][0] == '/' ? line.words[0] : service.address(line.words[0])}};
    for (size_t i = 1; i < line.words.size(); ++i) request.args.push_back(word_arg(line.words[i]));
    const Nanos end = monotonic_ns() + kFirstAnswer;
    while (monotonic_ns() < end) {
        service.send(request);
        const Nanos until = std::min(end, monotonic_ns() + kResendEvery);
        for (auto msgs = service.next(until); !msgs.empty(); msgs = service.next(until)) {
            for (const auto& m : msgs) {
                if (m.address == service.address("reply") && m.args.size() == 3 && text(m.args[0]) == std::to_string(seq)) {
                    const std::string note = text(m.args[2]);
                    if (text(m.args[1]) == "ok") {
                        std::printf("ok%s%s\n", note.empty() ? "" : ": ", note.c_str());
                        return 0;
                    }
                    std::fprintf(stderr, "refused: %s\n", note.c_str());
                    return kNoAnswer;
                }
                if (m.address == service.address("error") && m.args.size() == 2 && text(m.args[0]) == request.address) {
                    std::fprintf(stderr, "refused: %s\n", text(m.args[1]).c_str());
                    return kNoAnswer;
                }
            }
        }
    }
    return service.silent();
}

}
