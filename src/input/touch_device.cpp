#include "input/touch_device.h"

#include <libevdev/libevdev.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <climits>
#include <cstdarg>
#include <ctime>
#include <fcntl.h>
#include <linux/input.h>
#include <sys/ioctl.h>

namespace tto {

namespace {

std::atomic<uint64_t> g_complaints{0};

void libevdev_said(enum libevdev_log_priority priority, void*, const char*, int, const char*, const char*, va_list) {
    if (priority == LIBEVDEV_LOG_ERROR) g_complaints.fetch_add(1, std::memory_order_relaxed);
}

TouchTraits traits_of(libevdev* d) {
    auto key = [&](unsigned code) { return libevdev_has_event_code(d, EV_KEY, code) == 1; };
    auto abs = [&](unsigned code) { return libevdev_has_event_code(d, EV_ABS, code) == 1; };
    TouchTraits t;
    t.direct = libevdev_has_property(d, INPUT_PROP_DIRECT) == 1;
    t.mt_slots = abs(ABS_MT_SLOT) && !abs(ABS_MT_SLOT - 1);
    t.mt_xy = abs(ABS_MT_POSITION_X) && abs(ABS_MT_POSITION_Y);
    t.abs_xy = abs(ABS_X) && abs(ABS_Y);
    t.touch = key(BTN_TOUCH);
    t.finger_tool = key(BTN_TOOL_FINGER);
    t.pen = key(BTN_TOOL_PEN) || key(BTN_STYLUS);
    t.mouse_button = key(BTN_LEFT);
    return t;
}

Axis axis_of(libevdev* d, unsigned code) {
    const input_absinfo* i = libevdev_get_abs_info(d, code);
    return i ? Axis{i->minimum, i->maximum, i->resolution} : Axis{};
}

bool is_the_one_scanned(libevdev* d, const NodeInfo& n) {
    const char* phys = libevdev_get_phys(d);
    const UsbId id{uint16_t(libevdev_get_id_vendor(d)), uint16_t(libevdev_get_id_product(d))};
    return id == n.id && n.phys == (phys ? phys : "") && touch_kind(traits_of(d)) == n.kind();
}

}

void count_libevdev_complaints() { libevdev_set_log_function(libevdev_said, nullptr); }

uint64_t libevdev_complaints() { return g_complaints.load(std::memory_order_relaxed); }

int TouchDevice::open(const NodeInfo& n) {
    close();
    fd_.reset(::open(n.node.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC));
    if (!fd_) return errno;
    // before anything is queued: changing the clock of a client with pending events makes the kernel flush them and report SYN_DROPPED
    int clock = CLOCK_MONOTONIC;
    monotonic_ = ioctl(fd_.get(), EVIOCSCLOCKID, &clock) == 0;
    int rc = libevdev_new_from_fd(fd_.get(), &dev_);
    if (rc < 0) dev_ = nullptr;
    if (rc == 0 && !is_the_one_scanned(dev_, n)) rc = -ESTALE;
    if (rc < 0) {
        close();
        return -rc;
    }
    kind_ = n.kind();
    const bool multi = kind_ == TouchKind::multitouch;
    slots_ = multi ? std::max(1, libevdev_get_num_slots(dev_)) : 1;
    x_ = axis_of(dev_, multi ? ABS_MT_POSITION_X : ABS_X);
    y_ = axis_of(dev_, multi ? ABS_MT_POSITION_Y : ABS_Y);
    has_tool_ = multi && libevdev_has_event_code(dev_, EV_ABS, ABS_MT_TOOL_TYPE) == 1;
    down_ = false;
    return 0;
}

void TouchDevice::close() {
    if (dev_) libevdev_free(dev_);
    dev_ = nullptr;
    fd_.reset();
}

int TouchDevice::grab() { return -libevdev_grab(dev_, LIBEVDEV_GRAB); }

void TouchDevice::let_go() { libevdev_grab(dev_, LIBEVDEV_UNGRAB); }

int TouchDevice::try_grab() {
    int rc = grab();
    if (rc == 0) let_go();
    return rc;
}

TouchDevice::Event TouchDevice::next(Nanos& at) {
    for (;;) {
        input_event ev{};
        int rc = libevdev_next_event(dev_, LIBEVDEV_READ_FLAG_NORMAL, &ev);
        if (rc == LIBEVDEV_READ_STATUS_SYNC) {
            // an error in here comes again with the next read
            while (rc == LIBEVDEV_READ_STATUS_SYNC) rc = libevdev_next_event(dev_, LIBEVDEV_READ_FLAG_SYNC, &ev);
            return Event::resync;
        }
        if (rc == -EAGAIN) return Event::none;
        if (rc != LIBEVDEV_READ_STATUS_SUCCESS) {
            error_ = rc < 0 ? -rc : EIO;
            return Event::lost;
        }
        if (ev.type != EV_SYN || ev.code != SYN_REPORT) continue;
        at = Nanos(ev.input_event_sec) * kSec + Nanos(ev.input_event_usec) * kUs;
        if (!monotonic_) at += monotonic_ns() - realtime_ns();
        // value 1 marks the kernel's own release of every key when the device goes away or is reset: not a lift
        return ev.value == 1 ? Event::released : Event::frame;
    }
}

bool TouchDevice::read(ContactTracker& t) {
    if (kind_ == TouchKind::single) {
        const bool down = libevdev_get_event_value(dev_, EV_KEY, BTN_TOUCH) != 0;
        if (down && !down_) touch_number_ = touch_number_ == INT32_MAX ? 0 : touch_number_ + 1;
        down_ = down;
        t.raw(0) = RawSlot{down ? touch_number_ : -1, libevdev_get_event_value(dev_, EV_ABS, ABS_X), libevdev_get_event_value(dev_, EV_ABS, ABS_Y), false};
        return down;
    }
    bool any = false;
    for (int s = 0; s < t.slots(); ++s) {
        auto value = [&](unsigned code) { return libevdev_get_slot_value(dev_, unsigned(s), code); };
        RawSlot& r = t.raw(s);
        r.tracking = value(ABS_MT_TRACKING_ID);
        r.x = value(ABS_MT_POSITION_X);
        r.y = value(ABS_MT_POSITION_Y);
        r.palm = has_tool_ && value(ABS_MT_TOOL_TYPE) == MT_TOOL_PALM;
        any = any || r.tracking != -1;
    }
    return any;
}

int TouchDevice::discard() {
    input_event buf[64];
    for (;;) {
        ssize_t n = ::read(fd_.get(), buf, sizeof buf);
        if (n > 0) continue;
        if (n == 0) return ENODEV;
        if (errno == EINTR) continue;
        return errno == EAGAIN ? 0 : errno;
    }
}

}
