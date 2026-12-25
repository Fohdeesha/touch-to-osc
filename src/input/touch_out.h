#pragma once

#include "core/clock.h"
#include "core/fd.h"
#include "input/link.h"
#include "input/mapping.h"
#include "input/tracker.h"
#include "osc/osc.h"

#include <cstdint>
#include <string>

namespace tto {

// Called on the thread that reads the screen: nothing in here may wait.
class TouchOut {
public:
    virtual ~TouchOut() = default;
    // `at` is 0 when the contacts do not come from the screen
    virtual void send(const TouchEvent* events, int n, const Mapping& mapping, int32_t frame, Nanos at) = 0;
    virtual void still(Nanos /*at*/) {}
};

class OscTouchOut : public TouchOut {
public:
    OscTouchOut(const std::string& prefix, const std::string& id, ReaderLink& link);
    void send(const TouchEvent* events, int n, const Mapping& mapping, int32_t frame, Nanos at) override;

private:
    struct Bundle {
        // a full frame of the largest message (64-character prefix, 32-character id, a cancel) fits: 128 x 152 bytes + the header
        uint8_t buf[32768];
        osc::Writer writer{buf, sizeof buf};
        bool made = false;
    };
    void make(Bundle& b, bool plain, const TouchEvent* events, int n, const Mapping& mapping, int32_t frame, int64_t t_us);

    ReaderLink& link_;
    UniqueFd sock_;
    std::string down_, move_, up_, cancel_;
    Bundle full_, plain_;
};

}
