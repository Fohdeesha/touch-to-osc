#pragma once

#include "config/config.h"

#include <string>
#include <vector>

namespace tto {

struct TouchTraits {
    bool direct = false;
    bool mt_slots = false;
    bool mt_xy = false;
    bool abs_xy = false;
    bool touch = false;
    bool finger_tool = false;
    bool pen = false;
    bool mouse_button = false;
};

enum class TouchKind { none, multitouch, single };

TouchKind touch_kind(const TouchTraits& t, std::string* why = nullptr);

struct NodeInfo {
    std::string node;
    std::string sysname;
    int number = -1;
    std::string name;
    UsbId id;
    std::string phys;
    std::string usb_port;
    std::string usb_serial;
    TouchTraits traits;

    TouchKind kind(std::string* why = nullptr) const { return touch_kind(traits, why); }
    bool is_touchscreen() const { return kind() != TouchKind::none; }
    std::string port() const;
};

struct SysPaths {
    std::string sys_class_input = "/sys/class/input";
    std::string dev_input = "/dev/input";
};

std::vector<NodeInfo> scan_nodes(const SysPaths& paths = SysPaths());
bool matches(const DeviceConfig& d, const NodeInfo& n);
std::string usb_identity(const NodeInfo& n);
bool port_order(const NodeInfo& a, const NodeInfo& b);

// A capability list of the kernel's: words in hex, the highest first, each as long as one of its long integers. A program built
// for 32 bits gets them that long on any kernel.
bool in_bitmap(const std::string& words, unsigned bit, unsigned word_bits = 8 * sizeof(unsigned long));

}
