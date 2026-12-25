#pragma once

#include "core/clock.h"
#include "core/result.h"
#include "core/worker.h"

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace tto {

class FileWriter {
public:
    struct Outcome {
        std::string path;
        bool removed = false;
        Status result;
    };

    // `done` is called on the worker's thread after every outcome
    explicit FileWriter(Worker& worker, std::function<void()> done = nullptr);

    void write(const std::string& path, std::string contents) { queue(path, Job{false, std::move(contents), monotonic_ns()}); }
    void remove(const std::string& path) { queue(path, Job{true, std::string(), monotonic_ns()}); }
    std::vector<Outcome> outcomes();
    Nanos unfinished_since(const std::string& path) const;

private:
    struct Job {
        bool remove = false;
        std::string contents;
        Nanos since = 0;
    };
    struct Shared {
        std::mutex m;
        std::map<std::string, Job> pending;
        std::vector<Outcome> done;
        std::string path;
        Nanos since = 0;
        std::function<void()> tell;
        void finish(Outcome o);
    };
    void queue(const std::string& path, Job job);
    static void work(const std::shared_ptr<Shared>& sh, const std::string& path);

    Worker& worker_;
    std::shared_ptr<Shared> sh_;
};

}
