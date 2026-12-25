#pragma once

#include "input/probe.h"

#include <mutex>
#include <string>
#include <vector>

namespace tto {

// Which device reads which touchscreen. A screen that is read stays with its device; the ones left over are shared out among the
// devices without one. Those that say more about their screen choose first, so one matching by usb id alone never takes the screen
// another names by port. Of those that say as much, each gets the screen on the port it had one on before, so that two screens of a
// model do not change places when both are gone for a moment; the rest is shared out in USB port order.
class ScreenClaims {
public:
    explicit ScreenClaims(const std::vector<DeviceConfig>& devices);

    void set_device(size_t device, const DeviceConfig& d);
    void was_on(size_t device, const std::string& port);
    const NodeInfo* pick(size_t device, const std::vector<NodeInfo>& nodes);
    bool claim(size_t device, const NodeInfo& screen);
    void release(size_t device);
    bool claimed(const std::string& sysname);
    std::vector<int> matching(const std::vector<NodeInfo>& nodes);

private:
    struct Row {
        DeviceConfig config;
        std::string holds;
        std::string port;
    };
    bool held(const std::string& sysname) const;

    std::mutex m_;
    std::vector<Row> rows_;
};

}
