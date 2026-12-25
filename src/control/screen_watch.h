#pragma once

#include "core/fd.h"
#include "core/thread.h"
#include "input/claims.h"
#include "input/probe.h"

#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace tto {

// On a thread of its own, since reading an input device reads USB attributes, which wait for the USB device's lock.
class ScreenWatch {
public:
    struct Found {
        std::vector<std::string> unused;
        std::vector<int> matching;
        bool operator==(const Found& o) const { return unused == o.unused && matching == o.matching; }
    };

    // `news` is called on the thread
    ScreenWatch(ScreenClaims& claims, SysPaths paths, std::function<void()> news);
    ~ScreenWatch() {
        stop();
        thread_.join();
    }
    ScreenWatch(const ScreenWatch&) = delete;
    ScreenWatch& operator=(const ScreenWatch&) = delete;

    void start();
    void stop();
    bool ends_within(Nanos max) { return thread_.ends_within(max); }
    void look_soon() { wake(again_.get()); }
    bool take();
    const Found* last() const { return last_ ? &*last_ : nullptr; }

private:
    void run();
    void watch();
    bool stopped_within(int ms) const;
    std::vector<std::string> unread(const std::vector<NodeInfo>& nodes);

    ScreenClaims& claims_;
    SysPaths paths_;
    std::function<void()> news_;
    UniqueFd stop_;
    UniqueFd again_;
    std::mutex m_;
    std::optional<Found> found_;
    std::optional<Found> last_;
    Thread thread_;
};

}
