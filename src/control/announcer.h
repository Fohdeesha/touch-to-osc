#pragma once

#include "control/receivers.h"
#include "control/report.h"
#include "control/screens.h"
#include "control/status_feed.h"
#include "core/clock.h"

#include <cstdint>
#include <string>

namespace tto {

// It lets the touches out, since a receiver has to know which run a touch belongs to before it gets one.
class Announcer {
public:
    Announcer(Report& report, Receivers& receivers, Screens& screens)
        : report_(report), receivers_(receivers), screens_(screens), prefix_(report.prefix()), feed_(receivers, prefix_ + "/status_gen") {}

    void begin(Nanos now);
    bool begun() const { return counter_ > 0; }
    void beat(Nanos now, bool everything);
    void send_status_changes(Nanos now) { feed_.send_changes(report_.status(now), false); }
    void receivers_changed(Nanos now);
    void send_status_to(const Address& to, Nanos now);
    void bye();

private:
    void send_alive(const std::vector<Target>& to, Nanos now);
    void let_in(Nanos now);

    Report& report_;
    Receivers& receivers_;
    Screens& screens_;
    std::string prefix_;
    StatusFeed feed_;
    int32_t counter_ = 0;
};

}
