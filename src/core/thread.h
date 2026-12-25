#pragma once

#include "core/clock.h"

#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>

namespace tto {

// a thread whose end can be waited for with a limit, for one that the kernel may hold up
class Thread {
public:
    Thread() = default;
    ~Thread() { join(); }
    Thread(const Thread&) = delete;
    Thread& operator=(const Thread&) = delete;

    void start(std::function<void()> body);
    bool ends_within(Nanos max);
    void join();

private:
    std::thread thread_;
    std::mutex m_;
    std::condition_variable ended_;
    bool runs_ = false;
};

}
