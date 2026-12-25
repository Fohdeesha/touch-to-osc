#pragma once

#include "config/config.h"
#include "control/packets.h"
#include "control/requests.h"
#include "core/budget.h"
#include "core/fd.h"
#include "core/net.h"
#include "input/link.h"
#include "osc/osc.h"

#include <functional>
#include <map>
#include <string>
#include <vector>

namespace tto {

struct Target {
    Address to;
    Wants wants;
    // an alive went out to it, so it knows the run: it gets no touch before that
    bool greeted = false;
    bool has_status = false;
};

class Receivers {
public:
    explicit Receivers(std::vector<DestinationConfig> destinations);

    const std::vector<Target>& all() const { return all_; }
    const Target* find(const Address& a) const;
    bool any_wants_status() const;
    const Leases& leases() const { return leases_; }

    void set_destinations(std::vector<DestinationConfig> d);
    Leases::Outcome subscribe(const Address& to, int seconds, Nanos now, Wants wants);
    bool unsubscribe(const Address& to);
    std::vector<Lease> expire(Nanos now);
    std::vector<Lease> end_of_host(const std::string& ip);

    std::vector<Target> newcomers() const;
    void set_greeted(const Address& a);
    void set_has_status(const Address& a);
    void fill(DestSet& d) const;

    bool send(const Target& t, const Bytes& b);
    void tell(const osc::Message& m, const Address* asker = nullptr);
    void answer(const Address& to, const osc::Message& m);
    void answer_only(const Address& to, const Bytes& b) { send_bytes(to, b); }

    bool is_failing(const Address& a) const;
    std::vector<std::string> failures() const;
    void report_failures(Nanos now, const std::function<void(const std::string&)>& say);

private:
    struct Sending {
        bool failing = false;
        std::string error;
        uint64_t failed = 0;
        uint64_t reported = 0;
        bool told = false;
        Budget log{10 * kSec, 6, 300 * kSec};
    };
    // `anew`: who is there may be another program than before
    void rebuild(const Address* anew = nullptr);
    std::vector<Address> answered_at(const Address& to) const;
    bool send_bytes(const Address& to, const Bytes& b);

    UniqueFd fd_;
    std::vector<DestinationConfig> destinations_;
    Leases leases_;
    std::vector<Target> all_;
    std::map<std::string, Sending> sending_;
};

}
