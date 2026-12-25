#pragma once

#include "osc/osc.h"

#include <cstdint>
#include <functional>
#include <vector>

namespace tto {

using Bytes = std::vector<uint8_t>;

using Group = std::vector<osc::Message>;

// Strings go out in ASCII, as OSC has them. A plain receiver has an OSC library that takes only i, f and s, so 64-bit numbers go out as i.
Bytes packet(const osc::Message& m, bool plain = false);
// Each small enough for one Ethernet frame unless one group is larger: a packet cut into fragments is lost with any of them.
std::vector<Bytes> packets(const std::vector<Group>& groups, bool plain = false, const std::function<osc::Message()>& head = nullptr);

}
