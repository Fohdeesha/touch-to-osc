#pragma once

#include "core/clock.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace tto {

// Limits something whose cause can last for days: the first `burst` go through as they come (never closer together than
// `gap`), after that one every `slow`. What was held back is counted, so the next one through can say so.
class Budget {
public:
    constexpr Budget(Nanos gap, int burst, Nanos slow) : gap_(gap), slow_(slow), burst_(double(burst)) {}

    bool take(Nanos now) {
        if (wait(now) > 0) {
            ++skipped_;
            return false;
        }
        tokens_ = tokens_at(now) - 1.0;
        at_ = now;
        return true;
    }

    Nanos wait(Nanos now) const {
        if (!at_) return 0;
        double tokens = tokens_at(now);
        Nanos filled = tokens >= 1.0 ? 0 : std::max<Nanos>(1, Nanos(std::ceil((1.0 - tokens) * double(slow_))));
        return std::max({Nanos(0), filled, at_ + gap_ - now});
    }

    uint64_t take_skipped() {
        uint64_t n = skipped_;
        skipped_ = 0;
        return n;
    }

    struct Left {
        double tokens = 0;
        Nanos at = 0;
    };
    Left left() const { return {tokens_, at_}; }
    void set(Left l) {
        tokens_ = std::min(burst_, l.tokens);
        at_ = l.at;
    }

private:
    double tokens_at(Nanos now) const { return at_ ? std::min(burst_, tokens_ + double(now - at_) / double(slow_)) : burst_; }

    Nanos gap_;
    Nanos slow_;
    double burst_;
    double tokens_ = 0;
    Nanos at_ = 0;
    uint64_t skipped_ = 0;
};

}
