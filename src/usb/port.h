#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace tto {

struct UsbPaths {
    std::string devices = "/sys/bus/usb/devices";
    std::string hub_driver = "/sys/bus/usb/drivers/hub";
    std::string dev = "/dev/bus/usb";
    std::string port_status;
};

UsbPaths usb_paths_under(const std::string& root);

struct UsbPortRef {
    std::string path;
    std::string hub;
    std::string hub_interface;
    int bus = 0;
    int port = 0;
};

std::optional<UsbPortRef> parse_usb_port(const std::string& path);

enum class PortState { unknown, empty, setting_up, enumerated, stuck };

const char* port_state_text(PortState s);
PortState port_state_from(uint16_t port_status, bool device_present);

struct PortReading {
    PortState state = PortState::unknown;
    std::string why;
};
PortReading read_port(const UsbPortRef& ref, const UsbPaths& paths);

std::optional<std::vector<std::string>> usb_neighbours(const UsbPortRef& ref, const UsbPaths& paths);
std::string usb_target_text(const UsbPortRef& ref);

}
