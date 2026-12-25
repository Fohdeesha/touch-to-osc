#include "control/screen_watch.h"

#include "core/budget.h"
#include "core/folder_watch.h"
#include "core/log.h"
#include "core/process.h"
#include "core/text.h"

#include <algorithm>
#include <exception>
#include <iterator>
#include <poll.h>
#include <utility>

namespace tto {

namespace {

constexpr int kLookEveryMs = 5000;
// a screen counts as unread only when two looks this far apart say so: a reader may be about to take it
constexpr int kLookAgainMs = 500;
constexpr int kRestMs = 2000;

}

ScreenWatch::ScreenWatch(ScreenClaims& claims, SysPaths paths, std::function<void()> news)
    : claims_(claims), paths_(std::move(paths)), news_(std::move(news)), stop_(event_handle()), again_(event_handle()) {}

void ScreenWatch::start() {
    thread_.start([this] { run(); });
}

void ScreenWatch::stop() { wake(stop_.get()); }

bool ScreenWatch::take() {
    std::lock_guard<std::mutex> lock(m_);
    if (!found_) return false;
    last_ = std::exchange(found_, std::nullopt);
    return true;
}

bool ScreenWatch::stopped_within(int ms) const {
    pollfd p{stop_.get(), POLLIN, 0};
    return poll(&p, 1, ms) > 0;
}

void ScreenWatch::run() {
    set_thread_name("screens");
    Budget failures(60 * kSec, 1, 60 * kSec);
    do {
        try {
            return watch();
        } catch (const std::exception& e) {
            if (failures.take(monotonic_ns()))
                TTO_ERR("looking for touchscreens that no device reads failed on an internal error (%s); trying again in %d s", e.what(), kLookEveryMs / 1000);
        }
    } while (!stopped_within(kLookEveryMs));
}

std::vector<std::string> ScreenWatch::unread(const std::vector<NodeInfo>& nodes) {
    std::vector<std::string> out;
    for (const auto& n : nodes) {
        if (!n.is_touchscreen() || claims_.claimed(n.sysname)) continue;
        const std::string port = n.port();
        out.push_back((port.empty() ? "-" : port) + " " + n.id.text() + " " + printable(n.name));
    }
    std::sort(out.begin(), out.end());
    return out;
}

void ScreenWatch::watch() {
    FolderWatch folder(paths_.dev_input);
    std::optional<Found> last;
    for (;;) {
        const auto first = unread(scan_nodes(paths_));
        if (stopped_within(kLookAgainMs)) return;
        const auto nodes = scan_nodes(paths_);
        const auto second = unread(nodes);
        Found now;
        std::set_intersection(first.begin(), first.end(), second.begin(), second.end(), std::back_inserter(now.unused));
        now.matching = claims_.matching(nodes);
        if (!last || !(now == *last)) {
            last = now;
            {
                std::lock_guard<std::mutex> lock(m_);
                found_ = std::move(now);
            }
            news_();
        }
        if (stopped_within(kRestMs)) return;
        pollfd p[3] = {{stop_.get(), POLLIN, 0}, {folder.fd(), POLLIN, 0}, {again_.get(), POLLIN, 0}};
        if (poll(p, 3, kLookEveryMs - kRestMs) > 0 && p[0].revents) return;
        drain(again_.get());
        folder.look_again();
    }
}

}
