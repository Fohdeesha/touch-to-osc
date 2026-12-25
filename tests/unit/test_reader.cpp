#include "input/reader.h"

#include "support.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <linux/uinput.h>
#include <mutex>
#include <optional>
#include <random>
#include <stdexcept>
#include <sys/ioctl.h>
#include <thread>
#include <vector>

using namespace tto;

namespace {

bool can_make_screens() { return UniqueFd(open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC)).valid(); }

struct VirtualScreen {
    UniqueFd fd{open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC)};
    uint16_t product = uint16_t(std::random_device()() % 0xeffe + 0x1000);

    VirtualScreen() {
        for (int ev : {EV_SYN, EV_KEY, EV_ABS}) ioctl(fd.get(), UI_SET_EVBIT, ev);
        ioctl(fd.get(), UI_SET_KEYBIT, BTN_TOUCH);
        ioctl(fd.get(), UI_SET_PROPBIT, INPUT_PROP_DIRECT);
        const std::pair<uint16_t, int> axes[] = {
            {ABS_X, 1000}, {ABS_Y, 1000}, {ABS_MT_SLOT, 1}, {ABS_MT_POSITION_X, 1000}, {ABS_MT_POSITION_Y, 1000}, {ABS_MT_TRACKING_ID, 65535}};
        for (const auto& [code, max] : axes) {
            uinput_abs_setup a{};
            a.code = code;
            a.absinfo.maximum = max;
            ioctl(fd.get(), UI_ABS_SETUP, &a);
        }
        uinput_setup s{};
        s.id = {BUS_VIRTUAL, 0x7470, product, 1};
        std::snprintf(s.name, sizeof s.name, "tto-unit-screen");
        ioctl(fd.get(), UI_DEV_SETUP, &s);
        REQUIRE(ioctl(fd.get(), UI_DEV_CREATE) == 0);
    }
    ~VirtualScreen() { ioctl(fd.get(), UI_DEV_DESTROY); }
    void emit(uint16_t type, uint16_t code, int value) const {
        input_event e{};
        e.type = type;
        e.code = code;
        e.value = value;
        REQUIRE(write(fd.get(), &e, sizeof e) == ssize_t(sizeof e));
    }
    void touch(int tracking, int x) const {
        emit(EV_ABS, ABS_MT_SLOT, 0);
        emit(EV_ABS, ABS_MT_TRACKING_ID, tracking);
        if (tracking >= 0) {
            emit(EV_ABS, ABS_MT_POSITION_X, x);
            emit(EV_ABS, ABS_MT_POSITION_Y, 500);
        }
        emit(EV_KEY, BTN_TOUCH, tracking >= 0 ? 1 : 0);
        emit(EV_SYN, SYN_REPORT, 0);
    }
};

class Written : public TouchOut {
public:
    void send(const TouchEvent* events, int n, const Mapping&, int32_t, Nanos) override {
        std::lock_guard<std::mutex> lock(m_);
        for (const TouchEvent* e = events; e != events + n; ++e) {
            if (e->phase == fail_on_) {
                fail_on_.reset();
                throw std::runtime_error("made to fail");
            }
            const char* names[] = {"down", "move", "up", "cancel"};
            log_ += names[int(e->phase)] + std::to_string(e->contact) + (e->reason ? std::string("(") + e->reason + ")" : "") + " ";
        }
    }
    void fail_on(Phase p) {
        std::lock_guard<std::mutex> lock(m_);
        fail_on_ = p;
    }
    std::string log() {
        std::lock_guard<std::mutex> lock(m_);
        return log_;
    }

private:
    std::mutex m_;
    std::string log_;
    std::optional<Phase> fail_on_;
};

// closing a screen can take the kernel seconds on a busy machine
template <typename Check>
bool soon(Check check) {
    for (int i = 0; i < 30 * 200; ++i) {
        if (check()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}

NodeInfo node_of(const VirtualScreen& screen) {
    for (const auto& n : scan_nodes()) {
        if (n.id == UsbId{0x7470, screen.product}) return n;
    }
    FAIL("the virtual screen is not among the input devices");
    return {};
}

DeviceConfig config_of(const VirtualScreen& screen) {
    DeviceConfig d;
    d.id = d.label = "t";
    d.match_usb = UsbId{0x7470, screen.product};
    d.silence_ms = 0;
    return d;
}

struct Reading {
    VirtualScreen screen;
    ReaderLink link;
    UniqueFd news = event_handle();
    ScreenClaims claims{{config_of(screen)}};
    Written out;
    DeviceReader reader{config_of(screen), 0, link, claims, out};

    Reading() {
        link.notify_fd = news.get();
        link.wake = event_handle();
    }
    ~Reading() { stop(); }
    void stop() {
        link.stop = true;
        wake(link.wake.get());
    }
    bool connected() { return link.info.latest().connected; }
};

}

TEST_CASE("a contact is cancelled once when something inside the reader fails, and reading goes on" * doctest::skip(!can_make_screens())) {
    Reading r;
    const VirtualScreen& screen = r.screen;
    ReaderLink& link = r.link;
    Written& out = r.out;
    r.reader.start();
    REQUIRE(soon([&] { return r.connected(); }));
    screen.touch(1, 100);
    REQUIRE(soon([&] { return out.log() == "down1 "; }));
    CHECK(link.contacts == 1);

    out.fail_on(Phase::move);
    screen.touch(1, 200);
    REQUIRE(soon([&] { return out.log() == "down1 cancel1(device lost) "; }));
    CHECK(soon([&] { return link.contacts == 0; }));
    std::string said;
    auto connected_twice = [&] {
        for (ReaderEvent e; link.events.pop(e);) said += e.text + std::string("\n");
        return said.find(" connected: ") != said.rfind(" connected: ");
    };
    REQUIRE(soon(connected_twice));
    CHECK_HAS(said, "t: reading stopped on an internal error (made to fail); 1 contact cancelled; trying again in a second");
    screen.touch(1, 300);
    screen.touch(-1, 0);
    screen.touch(2, 400);
    CHECK(soon([&] { return out.log() == "down1 cancel1(device lost) down2 "; }));

    CHECK(link.sends);
    r.stop();
    REQUIRE(r.reader.ends_within(30 * kSec));
    CHECK_FALSE(link.sends);
    CHECK(out.log() == "down1 cancel1(device lost) down2 cancel2(stopping) ");
    CHECK(link.contacts == 0);
}

TEST_CASE("a finger that shows up as soon as a screen is opened was on it before" * doctest::skip(!can_make_screens())) {
    std::optional<Reading> reading;
    for (int tries = 0; tries < 20; ++tries) {
        reading.emplace();
        const std::string node = node_of(reading->screen).sysname;
        reading->reader.start();
        const Nanos began = monotonic_ns();
        Nanos not_yet = began;
        for (Nanos now = began; !reading->claims.claimed(node) && now - began < 5 * kSec; now = monotonic_ns()) not_yet = now;
        // a USB screen is only asked for reports once somebody has it open: then the fingers that are on it show up
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        reading->screen.touch(1, 100);
        // when this machine was too busy to do that in time it was a new touch, and says nothing
        if (monotonic_ns() - not_yet < 80 * kMs) break;
    }
    Reading& r = *reading;
    REQUIRE(soon([&] { return r.connected(); }));
    r.screen.touch(1, 200);
    r.screen.touch(-1, 0);
    r.screen.touch(2, 300);
    REQUIRE(soon([&] { return !r.out.log().empty(); }));
    CHECK(r.out.log() == "down1 ");
    CHECK(r.link.touches == 1);
}

TEST_CASE("a touchscreen that is there and cannot be opened says why") {
    TempDir dir;
    const SysPaths paths{dir.path + "/class", dir.path + "/dev"};
    const std::string at = paths.sys_class_input + "/event7/device";
    REQUIRE(std::system(("mkdir -p " + at + "/id " + at + "/capabilities " + paths.dev_input).c_str()) == 0);
    auto words = [](const std::vector<int>& bits) {
        constexpr int size = 8 * sizeof(unsigned long);
        std::vector<unsigned long> w(size_t(*std::max_element(bits.begin(), bits.end()) / size + 1));
        for (int b : bits) w[size_t(b / size)] |= 1UL << (b % size);
        std::string out;
        char hex[24];
        for (auto i = w.rbegin(); i != w.rend(); ++i) {
            std::snprintf(hex, sizeof hex, "%lx ", *i);
            out += hex;
        }
        return out;
    };
    spill(at + "/name", "made up\n");
    spill(at + "/id/vendor", "7470\n");
    spill(at + "/id/product", "0001\n");
    spill(at + "/properties", words({INPUT_PROP_DIRECT}));
    spill(at + "/capabilities/abs", words({ABS_MT_SLOT, ABS_MT_POSITION_X, ABS_MT_POSITION_Y}));
    DeviceConfig d;
    d.id = d.label = "t";
    d.match_usb = UsbId{0x7470, 1};
    REQUIRE(scan_nodes(paths).size() == 1);
    REQUIRE(scan_nodes(paths)[0].is_touchscreen());

    ReaderLink link;
    const UniqueFd news = event_handle();
    link.notify_fd = news.get();
    link.wake = event_handle();
    ScreenClaims claims({d});
    Written out;
    DeviceReader reader(d, 0, link, claims, out, paths);
    reader.start();
    const std::string node = paths.dev_input + "/event7";
    CHECK(soon([&] { return link.info.latest().state == DevState::not_connected; }));
    CHECK(std::string(link.info.latest().reason) == node + " went away while opening it: check the touchscreen's USB cable");
    spill(node, "no device");
    CHECK(soon([&] { return link.info.latest().state == DevState::read_error; }));
    CHECK_HAS(link.info.latest().reason, "cannot open " + node + ": ");
    CHECK_FALSE(link.sends);
    link.stop = true;
    wake(link.wake.get());
}

TEST_CASE("a node that is another device than the one found is not opened" * doctest::skip(!can_make_screens())) {
    VirtualScreen screen;
    const NodeInfo found = node_of(screen);
    TouchDevice d;
    REQUIRE(soon([&] { return d.open(found) == 0; }));
    CHECK(d.slots() == 2);
    // event numbers are used again: by the time it is opened the node may be what was plugged in next
    NodeInfo other = found;
    other.id.product ^= 1;
    CHECK(d.open(other) == ESTALE);
    CHECK_FALSE(d.is_open());
    other = found;
    other.phys = "usb-0000:00:14.0-3/input0";
    CHECK(d.open(other) == ESTALE);
    other = found;
    other.traits.mt_slots = false;
    CHECK(d.open(other) == ESTALE);
}
