#pragma once

#include "core/clock.h"

#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

namespace tto {

// A job the kernel holds up holds up the ones behind it and nobody else: whoever waits, waits with a limit, and a worker that goes
// away leaves such a thread behind. What a job uses has to outlive the worker for that reason, so it holds copies or shared pointers.
class Worker {
public:
    explicit Worker(const char* name);
    ~Worker();
    Worker(const Worker&) = delete;
    Worker& operator=(const Worker&) = delete;

    bool add(std::function<void()> job);
    bool idle() const;
    bool wait_idle(Nanos max) const;

private:
    struct Shared {
        std::mutex m;
        std::condition_variable changed;
        std::deque<std::function<void()>> jobs;
        bool busy = false;
        bool stop = false;
        bool idle() const { return jobs.empty() && !busy; }
    };
    static void loop(const std::shared_ptr<Shared>& sh, const char* name);

    const char* name_;
    std::shared_ptr<Shared> sh_;
    std::thread thread_;
};

}
