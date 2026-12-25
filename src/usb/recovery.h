#pragma once

#include "core/clock.h"
#include "usb/port.h"

namespace tto {

constexpr int kUsbResetsPerSpell = 5;
constexpr int kUsbResetsUntilBack = 10;
// how long a screen must stay read before its resets are forgotten: one that comes back for a moment after every
// reset would otherwise be reset every few seconds for as long as it is plugged in
constexpr Nanos kUsbBackLasts = 60 * kSec;

class UsbRecovery {
public:
    enum class Step { wait, reset, give_up };

    explicit UsbRecovery(int speedup = 1) : speedup_(speedup) {}
    Step observe(Nanos now, PortState state);
    void reset_done(Nanos now);
    void manual_reset_done(Nanos now);
    void hold();
    void start_over();
    bool back(Nanos now);
    int attempts() const { return attempts_; }
    int tries() const { return tries_; }
    bool held() const { return held_; }
    bool gave_up() const { return gave_up_; }
    Nanos wait_for(int attempts) const;

private:
    int speedup_ = 1;
    bool stuck_ = false;
    bool empty_ = false;
    bool held_ = false;
    bool gave_up_ = false;
    bool back_ = false;
    Nanos back_since_ = 0;
    Nanos stuck_since_ = 0;
    Nanos empty_since_ = 0;
    int attempts_ = 0;
    int tries_ = 0;
};

}
