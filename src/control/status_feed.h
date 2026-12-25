#pragma once

#include "control/packets.h"
#include "control/receivers.h"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace tto {

// `health`: of these all are sent when one changes, so that they never contradict each other
struct StatusPart {
    Group messages;
    bool health = false;
};

class StatusFeed {
public:
    StatusFeed(Receivers& receivers, std::string number_address) : receivers_(receivers), number_address_(std::move(number_address)) {}

    int32_t number() const { return number_; }
    void send_changes(const std::vector<StatusPart>& now, bool everything);
    // What changed goes to the others in the same step, since a change that only some of them heard of would otherwise count as told.
    void send_all_to(const std::vector<Target>& to, bool are_new, const std::vector<StatusPart>& now, const std::vector<Group>& extra = {});

private:
    std::vector<Group> changed(const std::vector<StatusPart>& now, bool everything);
    void send_numbered(const std::vector<Group>& groups, const std::vector<Target>& but);

    Receivers& receivers_;
    std::string number_address_;
    int32_t number_ = 1;
    std::map<std::string, Bytes> last_;
};

int32_t next_number(int32_t n);

}
