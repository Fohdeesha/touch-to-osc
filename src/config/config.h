#pragma once

#include "core/net.h"
#include "core/result.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace tto {

struct UsbId {
    uint16_t vendor = 0;
    uint16_t product = 0;

    std::string text() const;
    bool operator==(const UsbId& o) const { return vendor == o.vendor && product == o.product; }
};

struct DestinationConfig {
    Address address;
    bool touches = true;
    bool status = true;
    bool plain = false;

    std::string text() const;
    bool operator==(const DestinationConfig& o) const { return address == o.address && touches == o.touches && status == o.status && plain == o.plain; }
};

struct DeviceConfig {
    std::string id;
    std::string label;
    bool enabled = true;
    int rotation = 0;
    std::string mirror;
    std::vector<double> calibration;
    double aspect = 0;
    int silence_ms = 200;
    bool grab = true;
    std::optional<UsbId> match_usb;
    std::string match_serial;
    std::string match_port;
    bool usb_recovery = true;

    std::string match_text() const;
    // a serial alone names no screen: most have none, or all the same one
    bool names_a_screen() const { return match_usb || !match_port.empty(); }
};

struct Config {
    struct Osc {
        Address listen{"0.0.0.0", 9480};
        std::string prefix = "/touch";
        std::vector<std::string> allowed_ips;
        bool open_to_any = false;
    } osc;
    struct Log {
        std::string level = "info";
    } log;
    struct Paths {
        std::string settings = "/var/lib/touch-to-osc/settings.toml";
        std::string state = "/var/lib/touch-to-osc/state.toml";
    } paths;
    std::vector<DestinationConfig> destinations;
    std::vector<DeviceConfig> devices;

    const DeviceConfig* device(const std::string& id) const;
    const DestinationConfig* destination(const Address& at) const;
    bool allows(const std::string& ip) const;
    std::string device_ids() const;
};

constexpr size_t kMaxDevices = 16;
constexpr size_t kMaxDestinations = 16;
constexpr size_t kMaxAllowedIps = 64;
constexpr size_t kMaxConfigBytes = 1 << 20;

// `source` is what errors call the text; `path` is the file it is from, which no setting may name as a file to write
Result<Config> parse_config(const std::string& toml_text, const std::string& source, const std::string& path);
Result<std::string> read_config(const std::string& path);
Result<Config> load_config(const std::string& path);
std::vector<std::string> config_warnings(const Config& c);

std::optional<UsbId> parse_usb_id(const std::string& s);

std::string text_problem(const std::string& v, size_t max_len);
std::string usb_id_problem(const std::string& v);
std::string device_id_problem(const std::string& v);
std::string destination_problem(const std::string& v);
std::string host_problem(const std::string& ip);
bool names_a_host(const std::string& ip);

}
