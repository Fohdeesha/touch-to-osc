#include "control/screens.h"

#include "config/setting.h"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <unistd.h>

namespace tto {

namespace {

constexpr Nanos kLatencyWindow = 10 * kSec;
constexpr size_t kMaxLatencies = 4096;
constexpr Nanos kCountWindow = 60 * kSec;

}

Screens::Screens(const std::vector<DeviceConfig>& devices, const std::string& prefix, int notify_fd, SysPaths paths) : claims_(devices) {
    for (const auto& d : devices) {
        Screen& s = screens_.emplace_back();
        s.link.notify_fd = notify_fd;
        s.link.wake = event_handle();
        s.out = std::make_unique<OscTouchOut>(prefix, d.id, s.link);
        s.reader = std::make_unique<DeviceReader>(d, screens_.size() - 1, s.link, claims_, *s.out, paths);
        s.samples.push_back(Sample{monotonic_ns(), 0, 0});
    }
}

void Screens::start() {
    for (auto& s : screens_) s.reader->start();
}

void Screens::stop(bool restarting, Nanos max) {
    for (auto& s : screens_) {
        s.link.restarting.store(restarting);
        s.link.stop.store(true);
        wake(s.link.wake.get());
    }
    const Nanos until = monotonic_ns() + max;
    auto one_sends = [&] { return std::any_of(screens_.begin(), screens_.end(), [](const Screen& s) { return s.link.sends.load(); }); };
    while (one_sends() && monotonic_ns() < until) usleep(1000);
}

bool Screens::end_within(Nanos max) {
    const Nanos until = monotonic_ns() + max;
    return std::all_of(screens_.begin(), screens_.end(), [&](Screen& s) { return s.reader->ends_within(std::max<Nanos>(0, until - monotonic_ns())); });
}

bool Screens::settled() {
    for (size_t i = 0; i < screens_.size(); ++i) {
        if (info(i).state == DevState::starting) return false;
    }
    return true;
}

void Screens::send_touches_to(const Receivers& r) {
    for (auto& s : screens_) {
        r.fill(s.link.dests.back());
        s.link.dests.publish();
    }
}

void Screens::apply(size_t i, const DeviceConfig& before, const DeviceConfig& now) {
    Screen& s = screens_[i];
    s.link.want_enabled.store(now.enabled);
    s.link.silence_ms.store(now.silence_ms);
    const bool reopens = differ(before, now, Effect::reopens);
    if (reopens) claims_.set_device(i, now);
    {
        std::lock_guard<std::mutex> lock(s.link.cfg_mutex);
        s.link.next_cfg = now;
        const uint32_t gen = s.link.cfg_gen.load() + 1;
        if (reopens) s.reopened_by = gen;
        s.link.cfg_gen.store(gen);
    }
    wake(s.link.wake.get());
}

void Screens::set_mode(size_t i, ReadMode mode) {
    ReaderLink& l = screens_[i].link;
    if (l.mode.exchange(mode) != mode) wake(l.wake.get());
}

void Screens::sample(Nanos now) {
    for (auto& s : screens_) {
        uint32_t us;
        while (s.link.latency_us.pop(us)) s.latencies.emplace_back(now, us);
        while (!s.latencies.empty() && (now - s.latencies.front().first > kLatencyWindow || s.latencies.size() > kMaxLatencies)) s.latencies.pop_front();
        const uint64_t frames = s.link.touched_frames.load();
        const int64_t ns = s.link.touched_ns.load();
        if (frames > s.touched_frames && ns > s.touched_ns)
            s.rate_hz = float(std::round(double(frames - s.touched_frames) * 1e10 / double(ns - s.touched_ns)) / 10);
        s.touched_frames = frames;
        s.touched_ns = ns;
        s.samples.push_back(Sample{now, s.link.resyncs.load(), s.link.send_drops.load()});
        while (s.samples.size() > 2 && now - s.samples.front().at > kCountWindow) s.samples.pop_front();
    }
}

std::optional<std::pair<size_t, Nanos>> Screens::stalled(Nanos now) {
    for (size_t i = 0; i < screens_.size(); ++i) {
        ReaderLink& l = screens_[i].link;
        const Nanos last = l.last_frame_ns.load();
        if (screens_[i].stall.look(reader_overdue(l.silence_ms.load(), l.contacts.load(), last, now), now)) return std::pair{i, now - last};
    }
    return std::nullopt;
}

Screens::Rates Screens::rates(size_t i) const {
    const Screen& s = screens_[i];
    Rates r;
    r.rate_hz = s.rate_hz;
    r.resyncs = s.samples.back().resyncs - s.samples.front().resyncs;
    r.send_drops = s.samples.back().send_drops - s.samples.front().send_drops;
    std::vector<uint32_t> sorted;
    for (const auto& l : s.latencies) sorted.push_back(l.second);
    if (sorted.empty()) return r;
    std::sort(sorted.begin(), sorted.end());
    auto nth = [&](double share) { return int32_t(sorted[size_t(std::max(1.0, std::ceil(share * double(sorted.size())))) - 1]); };
    r.latency_us_p50 = nth(0.5);
    r.latency_us_p99 = nth(0.99);
    return r;
}

}
