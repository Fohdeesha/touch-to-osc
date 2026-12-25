#pragma once

#include "core/clock.h"
#include "core/fd.h"
#include "input/mapping.h"
#include "input/probe.h"
#include "input/tracker.h"

#include <string>

struct libevdev;

namespace tto {

class TouchDevice {
public:
    TouchDevice() = default;
    ~TouchDevice() { close(); }
    TouchDevice(const TouchDevice&) = delete;
    TouchDevice& operator=(const TouchDevice&) = delete;

    // ESTALE when the node is another device by now, since event numbers are used again
    int open(const NodeInfo& n);
    void close();
    bool is_open() const { return dev_ != nullptr; }
    int fd() const { return fd_.get(); }

    TouchKind kind() const { return kind_; }
    int slots() const { return slots_; }
    int read_slots() const { return slots_ < kMaxSlots ? slots_ : kMaxSlots; }
    Axis x() const { return x_; }
    Axis y() const { return y_; }

    int grab();
    void let_go();
    int try_grab();

    enum class Event { frame, resync, released, none, lost };
    Event next(Nanos& at);
    int error() const { return error_; }
    bool read(ContactTracker& t);
    int discard();

private:
    UniqueFd fd_;
    libevdev* dev_ = nullptr;
    TouchKind kind_ = TouchKind::none;
    int slots_ = 1;
    Axis x_, y_;
    bool monotonic_ = true;
    bool has_tool_ = false;
    bool down_ = false;
    int32_t touch_number_ = 0;
    int error_ = 0;
};

void count_libevdev_complaints();
uint64_t libevdev_complaints();

}
