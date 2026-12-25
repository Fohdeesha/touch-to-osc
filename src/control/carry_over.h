#pragma once

#include "control/requests.h"
#include "core/budget.h"
#include "core/net.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace tto {

// It goes through the environment, where a version other than this one may have put it, or may read it.
struct CarryOver {
    struct Held {
        Address to;
        int seconds = 0;
        Wants wants;
    };
    struct Request {
        Address from;
        int32_t seq = 0;
        std::vector<uint8_t> command;
        std::string note;
    };
    std::vector<Held> leases;
    Budget::Left restarts;
    std::optional<Request> request;

    void put() const;
    static CarryOver take(Nanos now);
};

}
