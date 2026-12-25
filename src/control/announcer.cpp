#include "control/announcer.h"

#include <algorithm>
#include <iterator>
#include <optional>

namespace tto {

void Announcer::send_alive(const std::vector<Target>& to, Nanos now) {
    if (to.empty()) return;
    const std::vector<Group> alive = report_.alive(counter_, feed_.number(), now);
    std::optional<std::vector<Group>> with_counters;
    for (const auto& t : to) {
        if (t.wants.status && !with_counters) {
            with_counters = alive;
            auto more = report_.counters(now);
            std::move(more.begin(), more.end(), std::back_inserter(*with_counters));
        }
        bool sent = true;
        for (const auto& b : packets(t.wants.status ? *with_counters : alive, t.wants.plain)) sent = receivers_.send(t, b) && sent;
        if (sent) receivers_.set_greeted(t.to);
    }
}

void Announcer::begin(Nanos now) {
    counter_ = 1;
    receivers_changed(now);
}

void Announcer::beat(Nanos now, bool everything) {
    feed_.send_changes(report_.status(now), everything);
    counter_ = next_number(counter_);
    const bool some_are_new = !receivers_.newcomers().empty();
    send_alive(receivers_.all(), now);
    if (some_are_new) let_in(now);
}

void Announcer::receivers_changed(Nanos now) {
    if (!begun()) return;
    send_alive(receivers_.newcomers(), now);
    let_in(now);
}

void Announcer::let_in(Nanos now) {
    screens_.send_touches_to(receivers_);
    std::vector<Target> fresh = receivers_.newcomers();
    fresh.erase(std::remove_if(fresh.begin(), fresh.end(), [](const Target& t) { return !t.greeted; }), fresh.end());
    if (fresh.empty()) return;
    feed_.send_all_to(fresh, true, report_.status(now));
    for (const auto& t : fresh) receivers_.set_has_status(t.to);
}

void Announcer::send_status_to(const Address& to, Nanos now) {
    const Target* known = receivers_.find(to);
    feed_.send_all_to({Target{to, Wants{false, true, known && known->wants.plain}}}, false, report_.status(now), report_.counters(now));
}

void Announcer::bye() {
    const Bytes b = packet({prefix_ + "/bye", {report_.run().number}});
    for (const auto& t : receivers_.all()) receivers_.send(t, b);
}

}
