#include "usb/hub.h"

#include "core/fd.h"
#include "core/file.h"
#include "core/process.h"
#include "core/text.h"

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>

namespace tto {

namespace {

Status write_text(const std::string& file, const std::string& text) {
    UniqueFd fd(open(file.c_str(), O_WRONLY | O_CLOEXEC));
    if (!fd) return err("cannot open " + file + ": " + errno_str());
    ssize_t n = write(fd.get(), text.data(), text.size());
    if (n != ssize_t(text.size())) return err("writing " + text + " to " + file + " failed: " + (n < 0 ? errno_str() : std::string("short write")));
    return {};
}

}

bool hub_present(const std::string& hub_interface, const UsbPaths& paths) { return access((paths.devices + "/" + hub_interface).c_str(), F_OK) == 0; }

bool hub_bound(const std::string& hub_interface, const UsbPaths& paths) { return access((paths.devices + "/" + hub_interface + "/driver").c_str(), F_OK) == 0; }

std::vector<std::string> hubs_in_marker(const std::string& marker) {
    std::vector<std::string> out;
    const auto text = marker.empty() ? Result<std::string>(err("")) : read_file(marker, 4096);
    if (!text) return out;
    for (const std::string& hub : split(*text, '\n')) {
        const bool names_a_hub =
            hub.size() > 4 && hub.size() <= 32 && hub.compare(hub.size() - 4, 4, ":1.0") == 0 && hub.find_first_not_of("0123456789-.:") == std::string::npos;
        if (names_a_hub && !has(out, hub)) out.push_back(hub);
    }
    return out;
}

Status mark_hub(const std::string& marker, const std::string& hub_interface) {
    if (marker.empty()) return {};
    std::vector<std::string> hubs = hubs_in_marker(marker);
    if (!has(hubs, hub_interface)) hubs.push_back(hub_interface);
    return write_file_atomic(marker, joined(hubs, "\n") + "\n");
}

void unmark_hub(const std::string& marker, const std::string& hub_interface) {
    std::vector<std::string> hubs = hubs_in_marker(marker);
    const auto gone = std::remove(hubs.begin(), hubs.end(), hub_interface);
    if (gone == hubs.end()) return;
    hubs.erase(gone, hubs.end());
    // a hub that stays in by mistake is found bound at the next start
    const Status done = hubs.empty() ? remove_file_durable(marker) : write_file_atomic(marker, joined(hubs, "\n") + "\n");
    (void)done;
}

Status bind_hub(const std::string& hub_interface, const UsbPaths& paths, const std::string& marker) {
    Status st;
    for (int tries = 0; hub_present(hub_interface, paths) && !hub_bound(hub_interface, paths); ++tries) {
        if (tries == 5)
            return err("the USB hub " + hub_interface + " could not be bound again (" + (st ? std::string("the kernel did not take it") : st.error()) +
                       "): every device on it stays off until it is: echo " + hub_interface + " > " + paths.hub_driver + "/bind, or reboot");
        if (tries) usleep(100000);
        st = write_text(paths.hub_driver + "/bind", hub_interface);
    }
    // one that is gone altogether is bound by the kernel when it comes back
    unmark_hub(marker, hub_interface);
    return {};
}

ResetReport reset_hub_of(const UsbPortRef& ref, const UsbPaths& paths, const std::string& marker, bool careful) {
    using Outcome = ResetReport::Outcome;
    const std::string& hub = ref.hub_interface;
    const Nanos began = monotonic_ns();
    ResetReport r;
    auto end = [&](Outcome o, const std::string& error = std::string()) {
        r.outcome = o;
        r.error = error;
        r.took = monotonic_ns() - began;
        return r;
    };
    auto others = usb_neighbours(ref, paths);
    if (others) r.others = *others;
    if (careful && !others)
        return end(Outcome::not_started, usb_target_text(ref) + " was not reset by itself: what else is plugged into it could not be read from " +
                                             paths.devices + "; a usb_reset you send resets it all the same");
    if (careful && !r.others.empty()) return end(Outcome::held);
    if (!hub_present(hub, paths))
        return end(Outcome::not_started, "the USB hub " + hub + " is not there, so there is nothing to reset: check the cable to it (an extender, a hub)");
    Status noted = mark_hub(marker, hub);
    if (!noted && careful)
        return end(Outcome::not_started, "the USB hub " + hub + " was not reset: touch-to-osc could not write " + marker + " (" + noted.error() +
                                             "), the note that lets it finish a reset a stop cuts short; check paths.state");
    Status un = write_text(paths.hub_driver + "/unbind", hub);
    if (!un && hub_bound(hub, paths)) {
        unmark_hub(marker, hub);
        return end(Outcome::failed, "the USB hub " + hub + " could not be reset (" + un.error() + ")" +
                                        (geteuid() == 0 ? "" : "; touch-to-osc must run as root to reset USB ports (its service does)"));
    }
    Status bound = write_text(paths.hub_driver + "/bind", hub);
    if (!hub_bound(hub, paths)) bound = bind_hub(hub, paths, marker);
    else unmark_hub(marker, hub);
    return bound ? end(Outcome::done) : end(Outcome::failed, bound.error());
}

}
