#include "usb/port.h"

#include "core/fd.h"
#include "core/process.h"
#include "core/text.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <linux/usbdevice_fs.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace tto {

namespace {

constexpr uint16_t kPortConnection = 0x0001;
constexpr uint16_t kPortEnable = 0x0002;

bool exists(const std::string& path) { return access(path.c_str(), F_OK) == 0; }

std::optional<int> small_number(const std::string& s, int max) {
    if (s.empty() || s.size() > 3 || s[0] == '0' || s.find_first_not_of("0123456789") != std::string::npos) return std::nullopt;
    int v = std::stoi(s);
    return v <= max ? std::optional<int>(v) : std::nullopt;
}

int read_int(const std::string& path) {
    std::ifstream in(path);
    int v = -1;
    return in >> v ? v : -1;
}

bool on_root_hub(const UsbPortRef& ref) { return starts_with(ref.hub, "usb"); }

}

UsbPaths usb_paths_under(const std::string& root) {
    UsbPaths p;
    if (root.empty()) return p;
    for (std::string* path : {&p.devices, &p.hub_driver, &p.dev}) *path = root + *path;
    p.port_status = root + "/port-status";
    return p;
}

std::optional<UsbPortRef> parse_usb_port(const std::string& path) {
    const size_t dash = path.find('-');
    if (dash == std::string::npos) return std::nullopt;
    const auto bus = small_number(path.substr(0, dash), 999);
    const std::vector<std::string> chain = split(path.substr(dash + 1), '.');
    if (!bus || chain.size() > 7) return std::nullopt;
    for (const auto& p : chain) {
        if (!small_number(p, 255)) return std::nullopt;
    }
    UsbPortRef r;
    r.path = path;
    r.bus = *bus;
    r.port = *small_number(chain.back(), 255);
    if (chain.size() == 1) {
        r.hub = "usb" + std::to_string(r.bus);
        r.hub_interface = std::to_string(r.bus) + "-0:1.0";
    } else {
        r.hub = path.substr(0, path.rfind('.'));
        r.hub_interface = r.hub + ":1.0";
    }
    return r;
}

const char* port_state_text(PortState s) {
    switch (s) {
    case PortState::unknown: return "unknown";
    case PortState::empty: return "nothing plugged in";
    case PortState::setting_up: return "being set up";
    case PortState::enumerated: return "set up";
    case PortState::stuck: return "plugged in but not set up";
    }
    return "?";
}

PortState port_state_from(uint16_t port_status, bool device_present) {
    if (device_present) return PortState::enumerated;
    if (!(port_status & kPortConnection)) return PortState::empty;
    // The kernel keeps the port enabled while it sets a device up (holding the hub's lock, so an unbind
    // would wait for it) and disables the port when it gives up.
    return (port_status & kPortEnable) ? PortState::setting_up : PortState::stuck;
}

PortReading read_port(const UsbPortRef& ref, const UsbPaths& paths) {
    const std::string device = paths.devices + "/" + ref.path, hub = paths.devices + "/" + ref.hub;
    if (exists(device)) return {PortState::enumerated, ""};
    if (!paths.port_status.empty()) {
        int status = read_int(paths.port_status + "/" + ref.path);
        if (status >= 0) return {port_state_from(uint16_t(status), false), ""};
    }
    const int bus = read_int(hub + "/busnum"), number = read_int(hub + "/devnum");
    if (bus <= 0 || number <= 0) return {PortState::unknown, "the USB hub " + ref.hub + " holding port " + ref.path + " is not there"};
    char node[256];
    std::snprintf(node, sizeof node, "%s/%03d/%03d", paths.dev.c_str(), bus, number);
    UniqueFd fd(open(node, O_RDWR | O_CLOEXEC));
    if (!fd) {
        std::string why = std::string("cannot open ") + node + ": " + errno_str();
        if (geteuid() != 0) why += "; touch-to-osc must run as root to watch USB ports (its service does), or usb_recovery must be turned off for this screen";
        return {PortState::unknown, why};
    }
    // a hub's own GET_STATUS request for one of its ports
    uint8_t answer[4] = {};
    usbdevfs_ctrltransfer c{};
    c.bRequestType = 0xA3;
    c.wIndex = uint16_t(ref.port);
    c.wLength = sizeof answer;
    c.timeout = 500;
    c.data = answer;
    const int n = ioctl(fd.get(), USBDEVFS_CONTROL, &c);
    if (n != int(sizeof answer))
        return {PortState::unknown, "reading the status of USB port " + ref.path + " failed: " + (n < 0 ? errno_str() : std::string("short answer"))};
    return {port_state_from(uint16_t(answer[0] | (answer[1] << 8)), exists(device)), ""};
}

std::optional<std::vector<std::string>> usb_neighbours(const UsbPortRef& ref, const UsbPaths& paths) {
    const std::string under = on_root_hub(ref) ? std::to_string(ref.bus) + "-" : ref.hub + ".";
    DIR* d = opendir(paths.devices.c_str());
    if (!d) return std::nullopt;
    std::vector<std::string> names;
    while (dirent* e = readdir(d)) {
        const std::string n = e->d_name;
        const bool is_device = n.find(':') == std::string::npos;
        const bool is_the_screen = n == ref.path || starts_with(n, ref.path + ".");
        if (is_device && starts_with(n, under) && !is_the_screen) names.push_back(n);
    }
    closedir(d);
    std::sort(names.begin(), names.end());
    for (std::string& n : names) {
        std::ifstream in(paths.devices + "/" + n + "/product");
        std::string product;
        std::getline(in, product);
        n = (product.empty() ? "a USB device" : printable(product)) + " (" + n + ")";
    }
    return names;
}

std::string usb_target_text(const UsbPortRef& ref) { return on_root_hub(ref) ? "USB bus " + std::to_string(ref.bus) : "the USB hub " + ref.hub; }

}
