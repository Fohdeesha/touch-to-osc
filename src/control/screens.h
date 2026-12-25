#pragma once

#include "config/config.h"
#include "control/receivers.h"
#include "control/stall.h"
#include "core/clock.h"
#include "input/claims.h"
#include "input/link.h"
#include "input/reader.h"
#include "input/touch_out.h"

#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace tto {

class Screens {
public:
    struct Rates {
        int32_t latency_us_p50 = 0;
        int32_t latency_us_p99 = 0;
        float rate_hz = 0;
        uint64_t resyncs = 0;
        uint64_t send_drops = 0;
    };

    Screens(const std::vector<DeviceConfig>& devices, const std::string& prefix, int notify_fd, SysPaths paths);
    ~Screens() { stop(false, 0); }

    size_t size() const { return screens_.size(); }
    ScreenClaims& claims() { return claims_; }

    void start();
    // Waits until no reader can send a touch any more, but not longer than that: one that looks at input devices can be held up by the
    // kernel for seconds.
    void stop(bool restarting, Nanos max);
    bool end_within(Nanos max);
    bool settled();

    void send_touches_to(const Receivers& r);
    void apply(size_t i, const DeviceConfig& before, const DeviceConfig& now);
    void set_mode(size_t i, ReadMode mode);
    ReadMode mode(size_t i) const { return screens_[i].link.mode.load(); }

    ReaderLink& link(size_t i) { return screens_[i].link; }
    DevInfo info(size_t i) { return screens_[i].link.info.latest(); }
    bool is_reopening(size_t i) { return info(i).cfg_gen < screens_[i].reopened_by; }

    void sample(Nanos now);
    std::optional<std::pair<size_t, Nanos>> stalled(Nanos now);
    Rates rates(size_t i) const;

private:
    struct Sample {
        Nanos at = 0;
        uint64_t resyncs = 0;
        uint64_t send_drops = 0;
    };
    struct Screen {
        ReaderLink link;
        std::unique_ptr<OscTouchOut> out;
        std::unique_ptr<DeviceReader> reader;
        uint32_t reopened_by = 0;
        StallWatch stall;
        std::deque<std::pair<Nanos, uint32_t>> latencies;
        std::deque<Sample> samples;
        uint64_t touched_frames = 0;
        int64_t touched_ns = 0;
        float rate_hz = 0;
    };

    ScreenClaims claims_;
    std::deque<Screen> screens_;
};

}
