#pragma once

#include "core/clock.h"
#include "core/result.h"
#include "usb/port.h"

#include <string>
#include <vector>

namespace tto {

// Resetting a hub means unbinding it from its driver and binding it again. In between, everything on it is off, so a file, the
// marker, names the hub for that long, one on each line: when something cuts the reset short, the next start finds it and binds the
// hub.

bool hub_present(const std::string& hub_interface, const UsbPaths& paths);
bool hub_bound(const std::string& hub_interface, const UsbPaths& paths);
std::vector<std::string> hubs_in_marker(const std::string& marker);
Status mark_hub(const std::string& marker, const std::string& hub_interface);
void unmark_hub(const std::string& marker, const std::string& hub_interface);

Status bind_hub(const std::string& hub_interface, const UsbPaths& paths, const std::string& marker);

struct ResetReport {
    enum class Outcome {
        done,
        failed,
        not_started,
        held,
    };
    Outcome outcome = Outcome::done;
    std::string error;
    std::vector<std::string> others;
    Nanos took = 0;
};
// `careful`: only when nothing else is on the hub, and not when its marker cannot be written. That is how touch-to-osc does it by itself.
ResetReport reset_hub_of(const UsbPortRef& ref, const UsbPaths& paths, const std::string& marker, bool careful);

}
