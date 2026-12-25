#pragma once

#include "core/budget.h"

#include <map>
#include <string>

namespace tto {

class HostBudgets {
public:
    explicit HostBudgets(Nanos gap) : gap_(gap) {}

    bool take(const std::string& ip, Nanos now) {
        if (by_host_.size() >= kMaxHosts && !by_host_.count(ip)) {
            forget_idle(now);
            // made-up senders must not fill the memory
            if (by_host_.size() >= kMaxHosts) return false;
        }
        return by_host_.emplace(ip, Budget(gap_, 1, gap_)).first->second.take(now);
    }

private:
    static constexpr size_t kMaxHosts = 1024;

    void forget_idle(Nanos now) {
        for (auto it = by_host_.begin(); it != by_host_.end();) it = it->second.wait(now) ? std::next(it) : by_host_.erase(it);
    }

    Nanos gap_;
    std::map<std::string, Budget> by_host_;
};

}
