#include "config/settings_file.h"
#include "core/process.h"
#include "core/text.h"
#include "input/claims.h"
#include "input/touch_device.h"
#include "tools/tools.h"
#include "usb/port.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <unistd.h>

namespace tto {

namespace {

void print_head(const NodeInfo& n) {
    std::printf("%s  \"%s\"\n", n.node.c_str(), printable(n.name).c_str());
    if (n.usb_port.empty()) std::printf("    id %s (not USB%s%s)\n", n.id.text().c_str(), n.phys.empty() ? "" : ", ", printable(n.phys).c_str());
    else std::printf("    usb %s, serial \"%s\", port %s\n", n.id.text().c_str(), printable(n.usb_serial).c_str(), n.usb_port.c_str());
}

void print_touch_details(const NodeInfo& n) {
    TouchDevice d;
    if (const int e = d.open(n)) {
        std::printf("    touch details unreadable: %s\n", open_problem(e).c_str());
        return;
    }
    const Axis x = d.x(), y = d.y();
    std::printf("    touchscreen, %s: %s at once, x %d..%d, y %d..%d", d.kind() == TouchKind::multitouch ? "multitouch" : "single touch",
                counted(uint64_t(d.slots()), "contact").c_str(), x.min, x.max, y.min, y.max);
    if (x.resolution > 0 && y.resolution > 0)
        std::printf(", %d units/mm (%.0f x %.0f mm)", x.resolution, (double(x.max) - double(x.min)) / x.resolution,
                    (double(y.max) - double(y.min)) / y.resolution);
    std::printf("\n");
    ContactTracker fingers(d.read_slots());
    if (d.read(fingers)) {
        // trying takes the screen for a moment, and whoever reads it now would miss a part of that touch
        std::printf("    being touched, so whether another program holds it was not tried\n");
        return;
    }
    if (const int e = d.try_grab(); e == EBUSY) std::printf("    held exclusively by another program (the touch-to-osc service?)\n");
    else if (e) std::printf("    cannot be held exclusively: %s\n", errno_str(e).c_str());
}

void print_usb_reach(const NodeInfo& n) {
    const auto ref = parse_usb_port(n.usb_port);
    if (!ref) return;
    const std::string target = "    a USB reset for it resets " + usb_target_text(*ref);
    const auto others = usb_neighbours(*ref, usb_paths_under(env_text("TTO_USB_ROOT")));
    if (!others) std::printf("%s; what else is on that cannot be read\n", target.c_str());
    else if (others->empty()) std::printf("%s, which holds nothing else\n", target.c_str());
    else
        std::printf("%s, which also holds %s\n    so usb_recovery never resets it by itself, only a usb_reset you send does\n", target.c_str(),
                    joined(*others).c_str());
}

void print_screen(const NodeInfo& n, const Config* config, const std::vector<const NodeInfo*>& reads) {
    print_head(n);
    print_touch_details(n);
    const auto reader = std::find(reads.begin(), reads.end(), &n);
    if (reader != reads.end()) std::printf("    read as device \"%s\" in the config\n", config->devices[size_t(reader - reads.begin())].id.c_str());
    else
        std::printf("    %s; to read it, add this to the config:\n%s", config ? "not read by the config" : "no config read",
                    block_for(n, config, "        ").c_str());
    print_usb_reach(n);
    std::printf("\n");
}

bool print_other(const NodeInfo& n, const Config* config, bool all) {
    std::string why;
    n.kind(&why);
    std::vector<std::string> named_by;
    for (const auto& d : config ? config->devices : std::vector<DeviceConfig>()) {
        if (matches(d, n)) named_by.push_back(d.id);
    }
    if (!all && named_by.empty()) return false;
    print_head(n);
    std::printf("    not a touchscreen: %s\n", why.c_str());
    for (const auto& id : named_by) std::printf("    matches device \"%s\" in the config, which will not use it: it is not a touchscreen\n", id.c_str());
    std::printf("\n");
    return true;
}

int list(const Config* config, const SysPaths& paths, bool all) {
    const auto nodes = scan_nodes(paths);
    if (nodes.empty()) {
        std::printf("no input devices found under %s\n", paths.sys_class_input.c_str());
        return 0;
    }
    const auto reads = config ? screens_for(*config, nodes) : std::vector<const NodeInfo*>();
    size_t screens = 0, left_out = 0;
    for (const auto& n : nodes) {
        if (!n.is_touchscreen()) continue;
        if (screens++ == 0) std::printf("touchscreens:\n\n");
        print_screen(n, config, reads);
    }
    if (screens == 0) std::printf("no touchscreens found\n\n");
    for (const auto& n : nodes) {
        if (!n.is_touchscreen() && !print_other(n, config, all)) ++left_out;
    }
    if (left_out) std::printf("%s (keyboards, buttons and the like): touch-to-osc --list --all shows them\n", counted(left_out, "other input device").c_str());
    for (size_t i = 0; i < reads.size(); ++i) {
        if (reads[i]) continue;
        const DeviceConfig& d = config->devices[i];
        const bool any = std::any_of(nodes.begin(), nodes.end(), [&](const NodeInfo& n) { return n.is_touchscreen() && matches(d, n); });
        std::printf("device \"%s\" in the config (%s): %s\n", d.id.c_str(), d.match_text().c_str(),
                    any ? "every touchscreen it matches is read by another device; set match_port to tell them apart" : "no touchscreen here matches it");
    }
    return 0;
}

}

std::vector<const NodeInfo*> screens_for(const Config& config, const std::vector<NodeInfo>& nodes) {
    ScreenClaims claims(config.devices);
    std::vector<const NodeInfo*> out;
    for (size_t i = 0; i < config.devices.size(); ++i) {
        out.push_back(claims.pick(i, nodes));
        if (out.back()) claims.claim(i, *out.back());
    }
    return out;
}

std::string block_for(const NodeInfo& n, const Config* config, const std::string& indent) {
    size_t k = config ? config->devices.size() + 1 : 1;
    while (config && config->device("screen" + std::to_string(k))) ++k;
    std::string out = indent + "[[device]]\n" + indent + "id = \"screen" + std::to_string(k) + "\"\n" + indent + "match_usb = " + quoted(n.id.text()) + "\n";
    if (const std::string port = n.port(); !port.empty()) out += indent + "match_port = " + quoted(port) + "\n";
    return out;
}

std::string open_problem(int error) {
    return errno_str(error) + (error == EACCES || error == EPERM ? " (run it with sudo, or as a member of the input group)" : "");
}

int list_screens(const CommandLine& line, const SysPaths& paths) {
    auto run = [&](const Config* c) { return line.touch_seconds ? wait_for_a_touch(c, paths, *line.touch_seconds) : list(c, paths, line.all); };
    if (!line.config_given && access(line.config.c_str(), F_OK) != 0) return run(nullptr);
    const auto file = load_config(line.config);
    if (!file) {
        std::fprintf(stderr, "(config not used: %s)\n", file.error().c_str());
        return run(nullptr);
    }
    const Config used = apply_overrides(*file, load_settings(*file).overrides);
    return run(&used);
}

}
