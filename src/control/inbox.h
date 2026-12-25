#pragma once

#include "control/carry_over.h"
#include "control/commands.h"
#include "control/host_budgets.h"
#include "control/receivers.h"
#include "control/requests.h"
#include "control/settings_store.h"
#include "core/budget.h"
#include "core/fd.h"
#include "core/net.h"
#include "osc/osc.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace tto {

class Inbox {
public:
    Inbox(UniqueFd port, const SettingsStore& settings, Receivers& receivers, Commands& commands, std::string prefix);

    int fd() const { return port_.get(); }
    bool take_packets();
    void restart_checked(const Commands::Outcome& o, Nanos now);
    void tick(Nanos now);

    const std::optional<CarryOver::Request>& restart_request() const { return restart_request_; }
    void keep_answer(const CarryOver::Request& r, Nanos now);

private:
    struct Waiting {
        Address from;
        std::string address;
        std::optional<int32_t> seq;
        std::vector<uint8_t> command;
    };

    void take(const osc::Packet& p, const Address& from, Nanos now);
    void take_from_outsider(const osc::Packet& p, const Address& from, Nanos now);
    void take_message(const osc::Message& m, const Address& from, Nanos now);
    void take_unreadable(const osc::Unreadable& u, const Address& from, Nanos now);
    void take_request(const osc::Message& m, const Address& from, Nanos now);

    void reply(const Address& to, int32_t seq, bool ok, const std::string& note);
    void refuse(const Address& from, const osc::Message& m, const std::string& why, Nanos now);
    void log_refusal(const std::string& at, const Address& from, const std::string& why, Nanos now);
    std::string outsider_reason(const std::string& ip) const;

    // Something sent this that got it from touch-to-osc: an app with its feedback on, or a router in a circle. An answer would come
    // back too, and be answered again, for ever.
    bool came_from_here(const std::string& at) const;
    void note_echo(const Address& from, const std::string& at, Nanos now);
    bool sends_echoes(const Address& from, Nanos now) const;

    std::string address(const char* rest) const { return prefix_ + "/" + rest; }

    UniqueFd port_;
    const SettingsStore& settings_;
    Receivers& receivers_;
    Commands& commands_;
    std::string prefix_;
    std::vector<uint8_t> buffer_;
    KeptReplies kept_;
    std::optional<Waiting> waiting_;
    std::optional<CarryOver::Request> restart_request_;
    std::map<std::string, Nanos> echoes_;

    HostBudgets outsiders_{5 * kSec};
    HostBudgets outsiders_subscribing_{5 * kSec};
    Budget outsider_answers_{0, 20, 50 * kMs};
    uint64_t unanswered_ = 0;

    Budget unanswered_log_{10 * kSec, 6, 60 * kSec};
    Budget outsider_log_{5 * kSec, 12, 60 * kSec};
    Budget refused_log_{5 * kSec, 12, 60 * kSec};
    Budget unreadable_log_{30 * kSec, 10, 600 * kSec};
    Budget echo_log_{30 * kSec, 5, 600 * kSec};
    Budget debug_log_{0, 200, 100 * kMs};
};

}
