#include "control/requests.h"

#include <algorithm>
#include <functional>
#include <string_view>

namespace tto {

std::string Wants::text() const { return std::string(touches && status ? "all" : touches ? "touches" : "status") + (plain ? " plain" : ""); }

Leases::Outcome Leases::subscribe(const Address& to, int seconds, Nanos now, Wants wants) {
    const Lease lease{to, now + Nanos(seconds) * kSec, wants};
    for (auto& l : leases_) {
        if (l.to != to) continue;
        l = lease;
        return Outcome::renewed;
    }
    if (leases_.size() >= kMaxLeases) return Outcome::full;
    leases_.push_back(lease);
    return Outcome::added;
}

const Lease* Leases::find(const Address& to) const {
    auto l = std::find_if(leases_.begin(), leases_.end(), [&](const Lease& x) { return x.to == to; });
    return l == leases_.end() ? nullptr : &*l;
}

namespace {

size_t hash_of(const std::vector<uint8_t>& bytes) {
    return std::hash<std::string_view>()(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
}

template <typename Pred>
std::vector<Lease> take_out(std::vector<Lease>& leases, Pred ends) {
    auto from = std::stable_partition(leases.begin(), leases.end(), [&](const Lease& l) { return !ends(l); });
    std::vector<Lease> out(from, leases.end());
    leases.erase(from, leases.end());
    return out;
}

}

bool Leases::unsubscribe(const Address& to) {
    return !take_out(leases_, [&](const Lease& l) { return l.to == to; }).empty();
}

std::vector<Lease> Leases::expire(Nanos now) {
    return take_out(leases_, [&](const Lease& l) { return l.until <= now; });
}

std::vector<Lease> Leases::end_of_host(const std::string& ip) {
    return take_out(leases_, [&](const Lease& l) { return l.to.ip == ip; });
}

void KeptReplies::expire(Nanos now) {
    for (auto it = by_host_.begin(); it != by_host_.end();) {
        auto& kept = it->second;
        while (!kept.empty() && now - kept.front().at > kKeepReplies) kept.pop_front();
        it = kept.empty() ? by_host_.erase(it) : std::next(it);
    }
}

KeptReplies::Lookup KeptReplies::find(const Address& from, int32_t seq, const std::vector<uint8_t>& command, Nanos now, Reply* out) {
    expire(now);
    auto host = by_host_.find(from.ip);
    if (host == by_host_.end()) return Lookup::none;
    for (const auto& k : host->second) {
        if (k.seq != seq || k.port != from.port) continue;
        if (k.command != hash_of(command)) return Lookup::conflict;
        *out = k.reply;
        return Lookup::repeat;
    }
    return Lookup::none;
}

void KeptReplies::keep(const Address& from, int32_t seq, const std::vector<uint8_t>& command, Reply reply, Nanos now) {
    expire(now);
    auto& kept = by_host_[from.ip];
    kept.push_back(Kept{from.port, seq, hash_of(command), std::move(reply), now});
    while (kept.size() > kKeptReplies) kept.pop_front();
    if (by_host_.size() <= kKeptHosts) return;
    // with every host let in, made-up senders must not fill the memory: the one quiet for longest goes
    by_host_.erase(std::min_element(by_host_.begin(), by_host_.end(), [](const auto& a, const auto& b) { return a.second.back().at < b.second.back().at; }));
}

}
