#include "input/probe.h"

#include "core/text.h"

#include <algorithm>
#include <cctype>
#include <climits>
#include <cstdlib>
#include <dirent.h>
#include <fstream>
#include <iterator>
#include <linux/input.h>
#include <unistd.h>

namespace tto {

namespace {

std::string read_line(const std::string& path) {
    std::ifstream in(path);
    std::string s;
    std::getline(in, s);
    return s;
}

// a serial can hold anything, line ends too
std::string read_whole(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::string s((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    while (!s.empty() && (s.back() == '\n' || s.back() == '\0')) s.pop_back();
    return s;
}

uint16_t read_hex(const std::string& path) { return uint16_t(std::strtoul(read_line(path).c_str(), nullptr, 16)); }

bool exists(const std::string& path) { return access(path.c_str(), F_OK) == 0; }

void find_usb_parent(const std::string& input_dir, NodeInfo& n) {
    char real[PATH_MAX];
    if (!realpath(input_dir.c_str(), real)) return;
    std::string p = real;
    for (size_t slash = p.rfind('/'); slash != std::string::npos && slash > 0; slash = p.rfind('/')) {
        p.resize(slash);
        if (!exists(p + "/idVendor") || !exists(p + "/busnum") || !exists(p + "/devpath")) continue;
        n.usb_port = p.substr(p.rfind('/') + 1);
        n.usb_serial = read_whole(p + "/serial");
        return;
    }
}

TouchTraits read_traits(const std::string& dev) {
    const std::string props = read_line(dev + "/properties"), abs = read_line(dev + "/capabilities/abs"), key = read_line(dev + "/capabilities/key");
    TouchTraits t;
    t.direct = in_bitmap(props, INPUT_PROP_DIRECT);
    // a device that claims every axis there is (some game controllers do) has the one before the slots too: it has no slots
    t.mt_slots = in_bitmap(abs, ABS_MT_SLOT) && !in_bitmap(abs, ABS_MT_SLOT - 1);
    t.mt_xy = in_bitmap(abs, ABS_MT_POSITION_X) && in_bitmap(abs, ABS_MT_POSITION_Y);
    t.abs_xy = in_bitmap(abs, ABS_X) && in_bitmap(abs, ABS_Y);
    t.touch = in_bitmap(key, BTN_TOUCH);
    t.finger_tool = in_bitmap(key, BTN_TOOL_FINGER);
    t.pen = in_bitmap(key, BTN_TOOL_PEN) || in_bitmap(key, BTN_STYLUS);
    t.mouse_button = in_bitmap(key, BTN_LEFT);
    return t;
}

}

bool in_bitmap(const std::string& words, unsigned bit, unsigned word_bits) {
    std::vector<std::string> w = split(words, ' ');
    w.erase(std::remove(w.begin(), w.end(), ""), w.end());
    const size_t i = bit / word_bits;
    return i < w.size() && (std::strtoull(w[w.size() - 1 - i].c_str(), nullptr, 16) >> (bit % word_bits)) & 1ULL;
}

TouchKind touch_kind(const TouchTraits& t, std::string* why) {
    auto none = [&](const char* text) {
        if (why) *why = text;
        return TouchKind::none;
    };
    // Not every driver says so of its touchscreens: usbtouchscreen (eGalax, ELO, 3M) does not. As udev has it, a device that is
    // touched is one too when it knows no finger, pen or mouse button, which touchpads, tablets and pointers do.
    if (!t.direct && !(t.touch && !t.finger_tool && !t.pen && !t.mouse_button)) return none("it is not a direct-touch device (a touchpad, mouse or keyboard?)");
    if (t.mt_slots && t.mt_xy) return TouchKind::multitouch;
    if (t.abs_xy && t.touch) return TouchKind::single;
    return none("it reports no touch positions");
}

std::string NodeInfo::port() const { return usb_port.empty() ? printable(phys) : usb_port; }

std::vector<NodeInfo> scan_nodes(const SysPaths& paths) {
    std::vector<NodeInfo> out;
    DIR* d = opendir(paths.sys_class_input.c_str());
    if (!d) return out;
    while (dirent* e = readdir(d)) {
        const std::string sysname = e->d_name, number = sysname.substr(std::min<size_t>(5, sysname.size()));
        if (!starts_with(sysname, "event") || number.empty() || number.size() > 9 || number.find_first_not_of("0123456789") != std::string::npos) continue;
        const std::string dev = paths.sys_class_input + "/" + sysname + "/device";
        NodeInfo n;
        n.sysname = sysname;
        n.number = std::stoi(number);
        n.node = paths.dev_input + "/" + sysname;
        n.name = read_line(dev + "/name");
        n.phys = read_line(dev + "/phys");
        n.id = UsbId{read_hex(dev + "/id/vendor"), read_hex(dev + "/id/product")};
        n.traits = read_traits(dev);
        find_usb_parent(dev, n);
        out.push_back(std::move(n));
    }
    closedir(d);
    std::sort(out.begin(), out.end(), [](const NodeInfo& a, const NodeInfo& b) { return a.number < b.number; });
    return out;
}

bool matches(const DeviceConfig& d, const NodeInfo& n) {
    if (d.match_usb && !(*d.match_usb == n.id)) return false;
    if (!d.match_serial.empty() && printable(n.usb_serial) != d.match_serial) return false;
    return d.match_port.empty() || n.port() == d.match_port;
}

std::string usb_identity(const NodeInfo& n) { return n.id.text() + (n.usb_serial.empty() ? "" : " " + printable(n.usb_serial)); }

bool port_order(const NodeInfo& a, const NodeInfo& b) {
    const std::string x = a.port(), y = b.port();
    auto digit = [](const std::string& s, size_t at) { return at < s.size() && std::isdigit((unsigned char)s[at]); };
    size_t i = 0, j = 0;
    while (i < x.size() && j < y.size()) {
        if (digit(x, i) && digit(y, j)) {
            unsigned long long nx = 0, ny = 0;
            for (; digit(x, i); ++i) nx = nx * 10 + unsigned(x[i] - '0');
            for (; digit(y, j); ++j) ny = ny * 10 + unsigned(y[j] - '0');
            if (nx != ny) return nx < ny;
            continue;
        }
        if (x[i] != y[j]) return x[i] < y[j];
        ++i;
        ++j;
    }
    if (x.size() - i != y.size() - j) return x.size() - i < y.size() - j;
    return a.number < b.number;
}

}
