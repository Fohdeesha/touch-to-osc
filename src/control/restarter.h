#pragma once

#include "core/budget.h"
#include "core/net.h"
#include "core/result.h"
#include "core/worker.h"

#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace tto {

// what a checked config file whose saved settings are refused exits with: touch-to-osc starts with it all the same
constexpr int kCheckSettingsRefused = 5;

// All of it is done on the file worker's thread, so the heartbeat goes on for as long as it takes.
class Restarter {
public:
    struct Plan {
        Address held;
        std::string settings_path;
        std::string settings;
        bool save = false;
    };
    struct Outcome {
        Status status;
        bool touched_settings = false;
    };

    // `done` is called on the worker's thread
    Restarter(std::string config_path, std::string exe, Worker& files, std::function<void()> done);

    Status begin(Plan plan, Nanos now);
    bool under_way() const { return job_ != nullptr; }
    std::optional<Outcome> outcome(Nanos now);
    // What has not begun to save never will; true when it had begun, so that the settings file may hold the plan's settings.
    bool give_up();

    // restarts are asked for over the network, and each one cancels every contact and fills the journal: ten in a row, then one every
    // 30 s, whether or not they come to anything
    Budget& budget() { return budget_; }

private:
    struct Job {
        std::mutex m;
        std::optional<Outcome> outcome;
        bool saving = false;
        bool given_up = false;
    };
    static Status check(const Plan& plan, const std::string& config_path, const std::string& exe);
    static Outcome work(Job& job, const Plan& plan, const std::string& config_path, const std::string& exe);

    std::string config_path_;
    std::string exe_;
    Worker& files_;
    std::function<void()> done_;
    Budget budget_{0, 10, 30 * kSec};
    std::shared_ptr<Job> job_;
    Nanos give_up_at_ = 0;
};

}
