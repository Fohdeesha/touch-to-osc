#include "core/worker.h"

#include "core/log.h"
#include "core/process.h"

#include <chrono>
#include <system_error>
#include <utility>

namespace tto {

Worker::Worker(const char* name) : name_(name), sh_(std::make_shared<Shared>()) {}

Worker::~Worker() {
    if (!thread_.joinable()) return;
    bool idle;
    {
        std::lock_guard<std::mutex> lock(sh_->m);
        sh_->stop = true;
        idle = sh_->idle();
    }
    sh_->changed.notify_all();
    if (idle) thread_.join();
    else thread_.detach();
}

bool Worker::add(std::function<void()> job) {
    if (!thread_.joinable()) {
        try {
            thread_ = std::thread([sh = sh_, name = name_] { loop(sh, name); });
        } catch (const std::system_error&) {
            return false;
        }
    }
    {
        std::lock_guard<std::mutex> lock(sh_->m);
        sh_->jobs.push_back(std::move(job));
    }
    sh_->changed.notify_all();
    return true;
}

bool Worker::idle() const {
    std::lock_guard<std::mutex> lock(sh_->m);
    return sh_->idle();
}

bool Worker::wait_idle(Nanos max) const {
    std::unique_lock<std::mutex> lock(sh_->m);
    return sh_->changed.wait_for(lock, std::chrono::nanoseconds(max), [&] { return sh_->idle(); });
}

void Worker::loop(const std::shared_ptr<Shared>& sh, const char* name) {
    set_thread_name(name);
    std::unique_lock<std::mutex> lock(sh->m);
    for (;;) {
        sh->changed.wait(lock, [&] { return sh->stop || !sh->jobs.empty(); });
        if (sh->jobs.empty()) return;
        auto job = std::move(sh->jobs.front());
        sh->jobs.pop_front();
        sh->busy = true;
        lock.unlock();
        try {
            job();
        } catch (...) {
            TTO_ERR("internal error in the \"%s\" thread: a job was given up", name);
        }
        // before the lock: what the job held is given back while nobody waits for it
        job = nullptr;
        lock.lock();
        sh->busy = false;
        sh->changed.notify_all();
    }
}

}
