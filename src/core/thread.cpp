#include "core/thread.h"

#include <chrono>
#include <system_error>
#include <utility>

namespace tto {

void Thread::start(std::function<void()> body) {
    runs_ = true;
    try {
        thread_ = std::thread([this, body = std::move(body)] {
            body();
            std::lock_guard<std::mutex> lock(m_);
            runs_ = false;
            ended_.notify_all();
        });
    } catch (const std::system_error&) {
        runs_ = false;
        throw;
    }
}

bool Thread::ends_within(Nanos max) {
    std::unique_lock<std::mutex> lock(m_);
    return ended_.wait_for(lock, std::chrono::nanoseconds(max), [this] { return !runs_; });
}

void Thread::join() {
    if (thread_.joinable()) thread_.join();
}

}
