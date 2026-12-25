#include "control/receivers.h"

#include "core/log.h"
#include "core/process.h"
#include "core/text.h"

#include <algorithm>
#include <cerrno>
#include <iterator>
#include <sys/socket.h>
#include <utility>

namespace tto {

static_assert(kMaxDestinations + kMaxLeases <= kMaxSendTargets, "every receiver has its place in what the readers send to");

Receivers::Receivers(std::vector<DestinationConfig> destinations) : fd_(sending_socket()), destinations_(std::move(destinations)) { rebuild(); }

const Target* Receivers::find(const Address& a) const {
    auto t = std::find_if(all_.begin(), all_.end(), [&](const Target& x) { return x.to == a; });
    return t == all_.end() ? nullptr : &*t;
}

bool Receivers::any_wants_status() const {
    return std::any_of(all_.begin(), all_.end(), [](const Target& t) { return t.wants.status; });
}

void Receivers::rebuild(const Address* anew) {
    std::vector<Target> now;
    auto add = [&](const Address& to, const Wants& w) {
        auto t = std::find_if(now.begin(), now.end(), [&](const Target& x) { return x.to == to; });
        if (t == now.end()) {
            now.push_back(Target{to, w});
            return;
        }
        t->wants.touches = t->wants.touches || w.touches;
        t->wants.status = t->wants.status || w.status;
        t->wants.plain = t->wants.plain || w.plain;
    };
    for (const auto& d : destinations_) add(d.address, Wants{d.touches, d.status, d.plain});
    for (const auto& l : leases_.all()) add(l.to, l.wants);
    for (auto& t : now) {
        const Target* before = find(t.to);
        if (!before || (anew && *anew == t.to)) continue;
        t.greeted = before->greeted;
        t.has_status = before->has_status && before->wants.status;
    }
    all_ = std::move(now);
    for (auto it = sending_.begin(); it != sending_.end();) {
        bool here = std::any_of(all_.begin(), all_.end(), [&](const Target& t) { return t.to.text() == it->first; });
        it = here ? std::next(it) : sending_.erase(it);
    }
}

void Receivers::set_destinations(std::vector<DestinationConfig> d) {
    destinations_ = std::move(d);
    rebuild();
}

Leases::Outcome Receivers::subscribe(const Address& to, int seconds, Nanos now, Wants wants) {
    auto outcome = leases_.subscribe(to, seconds, now, wants);
    rebuild(outcome == Leases::Outcome::added ? &to : nullptr);
    return outcome;
}

bool Receivers::unsubscribe(const Address& to) {
    bool had = leases_.unsubscribe(to);
    rebuild();
    return had;
}

std::vector<Lease> Receivers::expire(Nanos now) {
    auto ended = leases_.expire(now);
    if (!ended.empty()) rebuild();
    return ended;
}

std::vector<Lease> Receivers::end_of_host(const std::string& ip) {
    auto ended = leases_.end_of_host(ip);
    if (!ended.empty()) rebuild();
    return ended;
}

std::vector<Target> Receivers::newcomers() const {
    std::vector<Target> out;
    std::copy_if(all_.begin(), all_.end(), std::back_inserter(out), [](const Target& t) { return !t.greeted || (t.wants.status && !t.has_status); });
    return out;
}

void Receivers::set_greeted(const Address& a) {
    for (auto& t : all_) t.greeted = t.greeted || t.to == a;
}

void Receivers::set_has_status(const Address& a) {
    for (auto& t : all_) t.has_status = t.has_status || t.to == a;
}

void Receivers::fill(DestSet& d) const {
    d.n = 0;
    for (const auto& t : all_) {
        if (!t.wants.touches || !t.greeted || d.n == kMaxSendTargets) continue;
        d.addr[d.n] = to_sockaddr(t.to);
        d.plain[d.n++] = t.wants.plain;
    }
}

bool Receivers::send_bytes(const Address& to, const Bytes& b) {
    const sockaddr_in a = to_sockaddr(to);
    return sendto(fd_.get(), b.data(), b.size(), MSG_DONTWAIT | MSG_NOSIGNAL, reinterpret_cast<const sockaddr*>(&a), sizeof a) >= 0;
}

bool Receivers::send(const Target& t, const Bytes& b) {
    const bool sent = send_bytes(t.to, b);
    const int e = errno;
    Sending& s = sending_[t.to.text()];
    if (!sent) {
        ++s.failed;
        s.error = errno_str(e);
        s.failing = true;
        return false;
    }
    // only after a line that said it failed: sends that fail now and then must not log each time they work again
    if (s.failing && s.told) TTO_NOTICE("sending to %s works again", t.to.text().c_str());
    s.failing = s.told = false;
    return true;
}

std::vector<Address> Receivers::answered_at(const Address& to) const {
    std::vector<Address> out{to};
    for (const auto& l : leases_.all()) {
        if (l.to.ip == to.ip && l.to != to) out.push_back(l.to);
    }
    return out;
}

void Receivers::tell(const osc::Message& m, const Address* asker) {
    const Bytes b = packet(m);
    for (const auto& t : all_) {
        if (t.wants.status) send(t, b);
    }
    if (!asker) return;
    for (const Address& a : answered_at(*asker)) {
        const Target* t = find(a);
        if (!t || !t->wants.status) send_bytes(a, b);
    }
}

void Receivers::answer(const Address& to, const osc::Message& m) {
    const Bytes b = packet(m);
    for (const Address& a : answered_at(to)) send_bytes(a, b);
}

bool Receivers::is_failing(const Address& a) const {
    auto s = sending_.find(a.text());
    return s != sending_.end() && s->second.failing;
}

std::vector<std::string> Receivers::failures() const {
    std::vector<std::string> out;
    for (const auto& [to, s] : sending_) {
        if (s.failing) out.push_back(to + " fails: " + s.error);
    }
    return out;
}

void Receivers::report_failures(Nanos now, const std::function<void(const std::string&)>& say) {
    std::vector<std::string> texts;
    for (auto& [to, s] : sending_) {
        if (!s.failing || s.failed == s.reported || !s.log.take(now)) continue;
        texts.push_back(to + " failing: " + s.error + " (" + counted(s.failed - s.reported, "send") + ")");
        s.reported = s.failed;
        s.told = true;
    }
    // each of them is sent to receivers in its turn, which changes the list
    for (const auto& t : texts) say(t);
}

}
