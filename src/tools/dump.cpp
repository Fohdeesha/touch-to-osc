#include "config/settings_file.h"
#include "core/fd.h"
#include "core/text.h"
#include "input/claims.h"
#include "input/reader.h"
#include "tools/tools.h"

#include <cstdio>
#include <poll.h>

namespace tto {

namespace {

const char* phase_name(Phase p) {
    switch (p) {
    case Phase::down: return "down";
    case Phase::move: return "move";
    case Phase::up: return "up";
    case Phase::cancel: return "cancel";
    }
    return "?";
}

std::string line_start(Nanos at) {
    char b[48];
    std::snprintf(b, sizeof b, "%lld.%06lld", (long long)(at / kSec), (long long)(at % kSec / kUs));
    return b;
}

class PrintedTouches : public TouchOut {
public:
    void send(const TouchEvent* events, int n, const Mapping& mapping, int32_t frame, Nanos at) override {
        std::string line = line_start(at ? at : monotonic_ns()) + " frame " + std::to_string(frame);
        for (const TouchEvent* e = events; e != events + n; ++e) {
            float x, y;
            mapping.map(e->x, e->y, x, y);
            char b[96];
            std::snprintf(b, sizeof b, "  c%d %s %d,%d -> %.4f,%.4f", e->contact, phase_name(e->phase), e->x, e->y, double(x), double(y));
            line += b;
            if (e->reason) line += std::string(" (") + e->reason + ")";
        }
        std::puts(line.c_str());
        std::fflush(stdout);
    }
    void still(Nanos at) override {
        std::puts((line_start(at) + " (no change)").c_str());
        std::fflush(stdout);
    }
};

}

int dump_touches(const CommandLine& line, const SysPaths& paths) {
    const auto file = load_config(line.config);
    if (!file) {
        std::fprintf(stderr, "config refused: %s\n", file.error().c_str());
        return 2;
    }
    const Config config = apply_overrides(*file, load_settings(*file).overrides);
    const DeviceConfig* named = line.device.empty() ? &config.devices[0] : config.device(line.device);
    if (!named) {
        std::fprintf(stderr, "no device \"%s\" in the config (its devices: %s)\n", printable(line.device).c_str(), config.device_ids().c_str());
        return 1;
    }
    const size_t index = size_t(named - config.devices.data());
    DeviceConfig d = *named;
    // a running service must not lose the screen to this, and a screen that is turned off can be looked at all the same
    d.grab = false;
    d.enabled = true;

    ReaderLink link;
    const UniqueFd news = event_handle();
    link.notify_fd = news.get();
    link.wake = event_handle();
    ScreenClaims claims(config.devices);
    const auto nodes = scan_nodes(paths);
    const auto screens = screens_for(config, nodes);
    for (size_t i = 0; i < screens.size(); ++i) {
        if (i != index && screens[i]) claims.claim(i, *screens[i]);
    }
    std::printf("device %s: %s, rotation %d, mirror \"%s\"%s. Ctrl+C stops.\n", d.id.c_str(), d.match_text().c_str(), d.rotation, d.mirror.c_str(),
                d.calibration.empty() ? "" : ", calibrated");
    std::printf("each line: kernel time, frame, then per contact: id phase raw x,y -> display x,y (0..1 from the top left)\n");
    std::fflush(stdout);

    PrintedTouches out;
    DeviceReader reader(d, index, link, claims, out, paths);
    reader.start();
    bool ended = false;
    std::string why;
    while (!ended) {
        pollfd p{news.get(), POLLIN, 0};
        poll(&p, 1, -1);
        drain(news.get());
        const DevInfo& info = link.info.latest();
        ended = info.state != DevState::ok && info.state != DevState::starting;
        why = info.reason;
        if (info.state == DevState::grab_refused) why += ". If it is the service: systemctl stop touch-to-osc, dump, then systemctl start touch-to-osc";
        for (ReaderEvent e; link.events.pop(e);) std::puts(e.text);
        std::fflush(stdout);
    }
    link.stop.store(true);
    wake(link.wake.get());
    std::fprintf(stderr, "%s\n", why.c_str());
    return 1;
}

}
