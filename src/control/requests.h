#pragma once

#include "core/clock.h"
#include "core/net.h"

#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <vector>

namespace tto {

constexpr size_t kMaxLeases = 8;

struct Wants {
    bool touches = true;
    bool status = true;
    bool plain = false;

    std::string text() const;
    bool operator==(const Wants& o) const { return touches == o.touches && status == o.status && plain == o.plain; }
};

struct Lease {
    Address to;
    Nanos until = 0;
    Wants wants;

    // rounded up, so a lease that still runs never says 0
    int seconds_left(Nanos now) const { return until > now ? int((until - now + kSec - 1) / kSec) : 0; }
};

class Leases {
public:
    enum class Outcome { renewed, added, full };

    Outcome subscribe(const Address& to, int seconds, Nanos now, Wants wants);
    bool unsubscribe(const Address& to);
    std::vector<Lease> expire(Nanos now);
    std::vector<Lease> end_of_host(const std::string& ip);
    const Lease* find(const Address& to) const;
    const std::vector<Lease>& all() const { return leases_; }

private:
    std::vector<Lease> leases_;
};

constexpr Nanos kKeepReplies = 30 * kSec;
constexpr size_t kKeptReplies = 64;
constexpr size_t kKeptHosts = 256;

class KeptReplies {
public:
    struct Reply {
        bool ok = false;
        std::string note;
    };
    enum class Lookup { none, repeat, conflict };

    Lookup find(const Address& from, int32_t seq, const std::vector<uint8_t>& command, Nanos now, Reply* out);
    void keep(const Address& from, int32_t seq, const std::vector<uint8_t>& command, Reply reply, Nanos now);

private:
    struct Kept {
        uint16_t port = 0;
        int32_t seq = 0;
        size_t command = 0;
        Reply reply;
        Nanos at = 0;
    };
    void expire(Nanos now);

    std::map<std::string, std::deque<Kept>> by_host_;
};

}
