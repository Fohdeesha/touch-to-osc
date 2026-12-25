#include "usb/recovery.h"

#include <algorithm>

namespace tto {

namespace {

constexpr Nanos kEmptyForgets = 5 * kSec;

}

Nanos UsbRecovery::wait_for(int attempts) const {
    static const int steps[] = {10, 20, 40, 80, 160};
    return Nanos(steps[std::clamp(attempts, 0, 4)]) * kSec / speedup_;
}

UsbRecovery::Step UsbRecovery::observe(Nanos now, PortState state) {
    back_ = false;
    if (state == PortState::empty) {
        if (!empty_) {
            empty_ = true;
            empty_since_ = now;
        }
        if (held_ || gave_up_ || now - empty_since_ >= kEmptyForgets) {
            attempts_ = 0;
            held_ = false;
            gave_up_ = false;
        }
    } else {
        empty_ = false;
    }
    if (state != PortState::stuck) {
        stuck_ = false;
        return Step::wait;
    }
    if (!stuck_) {
        stuck_ = true;
        stuck_since_ = now;
    }
    if (held_ || gave_up_ || now - stuck_since_ < wait_for(attempts_)) return Step::wait;
    if (attempts_ >= kUsbResetsPerSpell || tries_ >= kUsbResetsUntilBack) {
        gave_up_ = true;
        return Step::give_up;
    }
    return Step::reset;
}

void UsbRecovery::reset_done(Nanos now) {
    if (attempts_ < 1000) ++attempts_;
    if (tries_ < 1000) ++tries_;
    stuck_ = true;
    stuck_since_ = now;
}

void UsbRecovery::manual_reset_done(Nanos now) {
    if (stuck_) stuck_since_ = now;
}

void UsbRecovery::hold() { held_ = true; }

void UsbRecovery::start_over() {
    stuck_ = false;
    empty_ = false;
    held_ = false;
    gave_up_ = false;
    back_ = false;
    attempts_ = 0;
    tries_ = 0;
}

bool UsbRecovery::back(Nanos now) {
    bool first = !back_;
    if (first) back_since_ = now;
    back_ = true;
    stuck_ = false;
    empty_ = false;
    held_ = false;
    if (now - back_since_ >= kUsbBackLasts / speedup_) {
        gave_up_ = false;
        attempts_ = 0;
        tries_ = 0;
    }
    return first;
}

}
