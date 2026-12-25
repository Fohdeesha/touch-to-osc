#include "input/touch_out.h"

#include "core/net.h"

#include <algorithm>
#include <sys/socket.h>

namespace tto {

OscTouchOut::OscTouchOut(const std::string& prefix, const std::string& id, ReaderLink& link) : link_(link), sock_(sending_socket()) {
    const std::string base = prefix + "/" + id + "/";
    down_ = base + "down";
    move_ = base + "move";
    up_ = base + "up";
    cancel_ = base + "cancel";
}

void OscTouchOut::make(Bundle& b, bool plain, const TouchEvent* events, int n, const Mapping& mapping, int32_t frame, int64_t t_us) {
    osc::Writer& w = b.writer;
    b.made = true;
    w.begin_bundle();
    for (const TouchEvent* e = events; e != events + n; ++e) {
        if (e->phase == Phase::cancel) {
            w.begin_message(cancel_.c_str(), plain ? "isi" : "isih");
            w.i(e->contact);
            w.s(e->reason);
        } else {
            const std::string& address = e->phase == Phase::down ? down_ : e->phase == Phase::move ? move_ : up_;
            float x, y;
            mapping.map(e->x, e->y, x, y);
            w.begin_message(address.c_str(), plain ? "iffi" : "iffih");
            w.i(e->contact);
            w.f(x);
            w.f(y);
        }
        w.i(frame);
        if (!plain) w.h(t_us);
        w.end_message();
    }
}

void OscTouchOut::send(const TouchEvent* events, int n, const Mapping& mapping, int32_t frame, Nanos at) {
    const Nanos now = monotonic_ns();
    const int64_t t_us = ((at ? at : now) + (realtime_ns() - now)) / kUs;
    const DestSet& to = link_.dests.latest();
    full_.made = plain_.made = false;
    for (uint32_t i = 0; i < to.n; ++i) {
        Bundle& b = to.plain[i] ? plain_ : full_;
        if (!b.made) make(b, to.plain[i], events, n, mapping, frame, t_us);
        const osc::Writer& w = b.writer;
        const auto* addr = reinterpret_cast<const sockaddr*>(&to.addr[i]);
        if (!w.ok() || sendto(sock_.get(), w.data(), w.size(), MSG_DONTWAIT | MSG_NOSIGNAL, addr, sizeof to.addr[i]) < 0)
            link_.send_drops.fetch_add(1, std::memory_order_relaxed);
    }
    if (!at) return;
    const Nanos took = monotonic_ns() - at;
    if (took >= 0) link_.latency_us.push(uint32_t(std::min<Nanos>(took / kUs, UINT32_MAX)));
}

}
