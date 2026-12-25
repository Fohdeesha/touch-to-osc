#include "core/clock.h"
#include "core/text.h"
#include "input/touch_device.h"
#include "input/tracker.h"
#include "tools/tools.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <memory>
#include <poll.h>

namespace tto {

namespace {

struct Watched {
    const NodeInfo* node = nullptr;
    TouchDevice device;
    ContactTracker fingers;

    enum class News { nothing, touched, gone };
    News look() {
        for (;;) {
            Nanos at = 0;
            TouchEvent events[kMaxFrameEvents];
            switch (device.next(at)) {
            case TouchDevice::Event::none: return News::nothing;
            case TouchDevice::Event::lost: return News::gone;
            case TouchDevice::Event::released: break;
            case TouchDevice::Event::frame:
            case TouchDevice::Event::resync:
                device.read(fingers);
                const int n = fingers.end_frame(events, at);
                if (std::any_of(events, events + n, [](const TouchEvent& e) { return e.phase == Phase::down; })) return News::touched;
                break;
            }
        }
    }
};

std::string called(const NodeInfo& n) { return n.node + " " + quoted(printable(n.name)); }

}

int wait_for_a_touch(const Config* config, const SysPaths& paths, int seconds) {
    const auto nodes = scan_nodes(paths);
    const auto reads = config ? screens_for(*config, nodes) : std::vector<const NodeInfo*>();
    std::vector<std::unique_ptr<Watched>> watched;
    for (const auto& n : nodes) {
        if (!n.is_touchscreen() || std::find(reads.begin(), reads.end(), &n) != reads.end()) continue;
        auto w = std::make_unique<Watched>();
        w->node = &n;
        if (const int e = w->device.open(n)) {
            std::printf("%s cannot be opened: %s\n", called(n).c_str(), open_problem(e).c_str());
            continue;
        }
        w->fingers.reset(w->device.read_slots());
        w->device.read(w->fingers);
        w->fingers.mute_down_slots();
        watched.push_back(std::move(w));
    }
    if (watched.empty()) {
        std::printf("no touchscreen here is left unread by the config; for the screens it reads: touch-to-osc --send identify 30, then touch-to-osc-watch\n");
        return 0;
    }
    std::printf("touch one of the %s that no device reads (waiting %d s; the screens the config reads are left alone)\n",
                counted(watched.size(), "touchscreen").c_str(), seconds);
    std::fflush(stdout);
    const Nanos until = monotonic_ns() + seconds * kSec;
    for (Nanos left = seconds * kSec; left > 0; left = until - monotonic_ns()) {
        std::vector<pollfd> p;
        for (const auto& w : watched) p.push_back({w->device.fd(), POLLIN, 0});
        if (poll(p.data(), nfds_t(p.size()), int(left / kMs) + 1) < 0 && errno != EINTR) return 4;
        for (size_t i = watched.size(); i-- > 0;) {
            if (!p[i].revents) continue;
            const NodeInfo& n = *watched[i]->node;
            const Watched::News news = watched[i]->look();
            if (news == Watched::News::touched) {
                const std::string port = n.port();
                std::printf("touched: %s, usb %s, port %s; to read it, add this to the config:\n%s", called(n).c_str(), n.id.text().c_str(),
                            port.empty() ? "?" : port.c_str(), block_for(n, config, "    ").c_str());
                return 0;
            }
            if (news != Watched::News::gone) continue;
            std::printf("%s was unplugged\n", called(n).c_str());
            watched.erase(watched.begin() + long(i));
        }
        if (watched.empty()) {
            std::printf("no touchscreen is left to wait for\n");
            return 1;
        }
    }
    std::printf("nothing was touched in %d s\n", seconds);
    return 1;
}

}
