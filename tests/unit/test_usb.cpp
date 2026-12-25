#include "usb/care.h"
#include "usb/hub.h"
#include "usb/port.h"
#include "usb/recovery.h"

#include "support.h"

#include <atomic>
#include <fcntl.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

using namespace tto;
using Step = UsbRecovery::Step;
using Outcome = ResetReport::Outcome;

namespace {

struct FakeUsb {
    TempDir dir;
    UsbPaths paths = usb_paths_under(dir.path);
    std::string marker = dir.path + "/state.toml.usb-reset";
    std::string bind = paths.hub_driver + "/bind", unbind = paths.hub_driver + "/unbind";

    FakeUsb() {
        make(paths.devices + "/3-0:1.0/driver");
        make(paths.hub_driver);
        make(paths.port_status);
        clear();
    }
    static void make(const std::string& folder) { REQUIRE(std::system(("mkdir -p " + folder).c_str()) == 0); }
    void clear() const {
        spill(bind, "");
        spill(unbind, "");
    }
    void set_bound(bool on) const { on ? mkdir((paths.devices + "/3-0:1.0/driver").c_str(), 0755) : rmdir((paths.devices + "/3-0:1.0/driver").c_str()); }
    void plug(const std::string& port, const std::string& product) const {
        make(paths.devices + "/" + port);
        if (!product.empty()) spill(paths.devices + "/" + port + "/product", product + "\n");
    }
    void status(const std::string& port, int bits) const { spill(paths.port_status + "/" + port, std::to_string(bits)); }
    bool was_reset() const { return slurp(unbind).find("3-0:1.0") == 0; }
    bool was_bound() const { return slurp(bind).find("3-0:1.0") == 0; }
    bool has_marker() const { return access(marker.c_str(), F_OK) == 0; }
};

const UsbPortRef k33 = *parse_usb_port("3-3");

DeviceConfig screen_config(const std::string& id, const std::string& port = "") {
    DeviceConfig d;
    d.id = d.label = id;
    d.match_usb = UsbId{1, 2};
    d.match_port = port;
    return d;
}

// a supervisor whose clock is set by hand: one step is one second on the fake tree, which is ten of the real waits
struct Care {
    FakeUsb usb;
    std::vector<std::string> said;
    std::vector<UsbCare::Seen> seen;
    std::string moved;
    Nanos now = 1000 * kSec;
    UsbCare care;

    explicit Care(const std::vector<DeviceConfig>& screens)
        : seen(screens.size()),
          care(screens, "/touch", usb.dir.path, usb.marker,
               {[this](size_t, log::Level, const std::string& t) { said.push_back(t); },
                [this](size_t i, const std::string& p) { moved += std::to_string(i) + "=" + p + ";"; }, [] {}}) {}

    void settle() {
        REQUIRE(care.wait_idle(3 * kSec));
        care.collect(now);
        REQUIRE(care.wait_idle(3 * kSec));
        care.collect(now);
    }
    void step(int times = 1) {
        for (int i = 0; i < times; ++i) {
            now += kSec / 2;
            care.look(now, seen);
            settle();
        }
    }
    int count(const std::string& part) const {
        int n = 0;
        for (const auto& s : said) n += s.find(part) != std::string::npos ? 1 : 0;
        return n;
    }
    std::string last() const { return said.empty() ? "" : said.back(); }
};

}

TEST_CASE("USB port paths name the hub that holds the port") {
    auto a = parse_usb_port("3-3");
    REQUIRE(a);
    CHECK(a->bus == 3);
    CHECK(a->port == 3);
    CHECK(a->hub == "usb3");
    CHECK(a->hub_interface == "3-0:1.0");
    auto b = parse_usb_port("3-1.2");
    REQUIRE(b);
    CHECK(b->hub == "3-1");
    CHECK(b->hub_interface == "3-1:1.0");
    CHECK(b->port == 2);
    auto c = parse_usb_port("1-1.4.3");
    REQUIRE(c);
    CHECK(c->hub == "1-1.4");
    CHECK(c->hub_interface == "1-1.4:1.0");
    CHECK(c->port == 3);
    for (const char* bad : {"", "3", "3-", "-3", "03-3", "3-0", "3-256", "a-b", "3-1..2", "3-1.", "tto-pa-123", "usb3", "3-1-2", "1-1.1.1.1.1.1.1.1"})
        CHECK_MESSAGE(!parse_usb_port(bad), bad);
}

TEST_CASE("recovery waits 10 s on a stuck port, then backs off, and never acts on an empty one") {
    UsbRecovery r;
    const Nanos s = kSec;
    CHECK(r.observe(0, PortState::stuck) == Step::wait);
    CHECK(r.observe(9 * s, PortState::stuck) == Step::wait);
    CHECK(r.observe(10 * s, PortState::stuck) == Step::reset);
    r.reset_done(10 * s);
    CHECK(r.attempts() == 1);
    CHECK(r.observe(29 * s, PortState::stuck) == Step::wait);
    CHECK(r.observe(30 * s, PortState::stuck) == Step::reset);
    r.reset_done(30 * s);
    CHECK(r.observe(69 * s, PortState::stuck) == Step::wait);
    CHECK(r.observe(70 * s, PortState::stuck) == Step::reset);
    CHECK(r.wait_for(2) == 40 * s);
    CHECK(r.wait_for(4) == 160 * s);
    CHECK(r.wait_for(9) == 160 * s);
    CHECK(UsbRecovery(10).wait_for(0) == s);
    for (Nanos t = 0; t < 1000 * s; t += s) CHECK(r.observe(2000 * s + t, PortState::empty) == Step::wait);
}

TEST_CASE("recovery stops after 5 resets that did not bring the screen back, and says so once") {
    UsbRecovery r;
    const Nanos s = kSec;
    Nanos t = 0;
    r.observe(t, PortState::stuck);
    for (int i = 0; i < kUsbResetsPerSpell; ++i) {
        t += r.wait_for(i);
        CHECK(r.observe(t - 1, PortState::stuck) == Step::wait);
        REQUIRE(r.observe(t, PortState::stuck) == Step::reset);
        r.reset_done(t);
    }
    CHECK(r.attempts() == 5);
    CHECK(r.tries() == 5);
    CHECK_FALSE(r.gave_up());
    CHECK(r.observe(t + 159 * s, PortState::stuck) == Step::wait);
    CHECK(r.observe(t + 160 * s, PortState::stuck) == Step::give_up);
    CHECK(r.gave_up());
    for (Nanos u = 161 * s; u < 3600 * s; u += 7 * s) CHECK(r.observe(t + u, PortState::stuck) == Step::wait);
    r.observe(t + 3600 * s, PortState::empty);
    CHECK_FALSE(r.gave_up());
    CHECK(r.attempts() == 0);
    CHECK(r.tries() == 5);
    r.observe(t + 3601 * s, PortState::stuck);
    CHECK(r.observe(t + 3611 * s, PortState::stuck) == Step::reset);
}

TEST_CASE("an unplug starts the tries over, up to 10 resets in all until the screen reads again") {
    UsbRecovery r;
    const Nanos s = kSec;
    Nanos t = 0;
    auto spell = [&](int resets) {
        r.observe(t, PortState::stuck);
        for (int i = 0; i < resets; ++i) {
            t += r.wait_for(i);
            REQUIRE(r.observe(t, PortState::stuck) == Step::reset);
            r.reset_done(t);
        }
        t += r.wait_for(resets);
        CHECK(r.observe(t, PortState::stuck) == Step::give_up);
        r.observe(t + s, PortState::empty);
        t += 7 * s;
        r.observe(t, PortState::empty);
    };
    spell(5);
    CHECK(r.tries() == 5);
    CHECK_FALSE(r.gave_up());
    spell(5);
    CHECK(r.tries() == 10);
    spell(0);
    r.start_over();
    CHECK(r.tries() == 0);
    r.observe(t, PortState::stuck);
    CHECK(r.observe(t + 10 * s, PortState::stuck) == Step::reset);
}

TEST_CASE("a held reset stops the tries until an unplug or the screen reading again") {
    UsbRecovery r;
    const Nanos s = kSec;
    r.observe(0, PortState::stuck);
    REQUIRE(r.observe(10 * s, PortState::stuck) == Step::reset);
    r.hold();
    CHECK(r.held());
    CHECK(r.tries() == 0);
    for (Nanos t = 11 * s; t < 3600 * s; t += 7 * s) CHECK(r.observe(t, PortState::stuck) == Step::wait);
    r.observe(3600 * s, PortState::empty);
    CHECK_FALSE(r.held());
    r.observe(3601 * s, PortState::stuck);
    CHECK(r.observe(3610 * s, PortState::stuck) == Step::wait);
    CHECK(r.observe(3611 * s, PortState::stuck) == Step::reset);
    r.hold();
    r.start_over();
    CHECK_FALSE(r.held());
}

TEST_CASE("a moment of an empty port keeps the backoff; a real unplug forgets it; the screen coming back forgets it") {
    UsbRecovery r;
    const Nanos s = kSec;
    r.observe(0, PortState::stuck);
    r.reset_done(10 * s);
    r.reset_done(11 * s);
    CHECK(r.attempts() == 2);
    r.observe(12 * s, PortState::empty);
    r.observe(16 * s, PortState::empty);
    CHECK(r.attempts() == 2);
    r.observe(17 * s, PortState::empty);
    CHECK(r.attempts() == 0);
    r.reset_done(20 * s);
    r.observe(21 * s, PortState::enumerated);
    r.observe(22 * s, PortState::unknown);
    CHECK(r.attempts() == 1);
    r.start_over();
    CHECK(r.attempts() == 0);
    CHECK(r.observe(30 * s, PortState::stuck) == Step::wait);
    CHECK(r.observe(40 * s, PortState::stuck) == Step::reset);
}

TEST_CASE("another state between stuck readings starts the wait again") {
    UsbRecovery r;
    const Nanos s = kSec;
    r.observe(0, PortState::stuck);
    r.observe(8 * s, PortState::enumerated);
    CHECK(r.observe(9 * s, PortState::stuck) == Step::wait);
    CHECK(r.observe(18 * s, PortState::stuck) == Step::wait);
    CHECK(r.observe(19 * s, PortState::stuck) == Step::reset);
    UsbRecovery k;
    k.observe(0, PortState::stuck);
    CHECK(k.observe(9 * s, PortState::setting_up) == Step::wait);
    CHECK(k.observe(10 * s, PortState::stuck) == Step::wait);
    CHECK(k.observe(19 * s, PortState::stuck) == Step::wait);
    CHECK(k.observe(20 * s, PortState::stuck) == Step::reset);
}

TEST_CASE("the port status bits: a port the kernel is still setting up is not stuck") {
    CHECK(port_state_from(0x0000, false) == PortState::empty);
    CHECK(port_state_from(0x0100, false) == PortState::empty);
    CHECK(port_state_from(0x0101, false) == PortState::stuck);
    CHECK(port_state_from(0x0103, false) == PortState::setting_up);
    CHECK(port_state_from(0x0103, true) == PortState::enumerated);
    CHECK(port_state_from(0x0101, true) == PortState::enumerated);
    CHECK(port_state_from(0x0000, true) == PortState::enumerated);
}

TEST_CASE("a screen that reads again for a moment keeps its count of resets; one that stays read loses it") {
    UsbRecovery r;
    const Nanos s = kSec;
    r.observe(0, PortState::stuck);
    REQUIRE(r.observe(10 * s, PortState::stuck) == Step::reset);
    r.reset_done(10 * s);
    CHECK(r.back(12 * s));
    CHECK_FALSE(r.back(13 * s));
    CHECK(r.attempts() == 1);
    CHECK(r.tries() == 1);
    CHECK(r.observe(15 * s, PortState::stuck) == Step::wait);
    CHECK(r.observe(34 * s, PortState::stuck) == Step::wait);
    CHECK(r.observe(35 * s, PortState::stuck) == Step::reset);
    r.reset_done(35 * s);
    CHECK(r.back(40 * s));
    CHECK(r.tries() == 2);
    for (Nanos t = 41 * s; t < 100 * s; t += s) CHECK_FALSE(r.back(t));
    CHECK(r.tries() == 2);
    CHECK_FALSE(r.back(100 * s));
    CHECK(r.tries() == 0);
    CHECK(r.attempts() == 0);
    r.observe(200 * s, PortState::stuck);
    CHECK(r.observe(209 * s, PortState::stuck) == Step::wait);
    CHECK(r.observe(210 * s, PortState::stuck) == Step::reset);
}

TEST_CASE("a screen that comes back for a moment after every reset is reset 5 times, not for ever") {
    UsbRecovery r;
    const Nanos s = kSec;
    Nanos t = 0;
    int resets = 0;
    bool gave_up = false;
    for (int round = 0; round < 40 && !gave_up; ++round) {
        r.observe(t, PortState::stuck);
        for (int k = 0; k < 400; ++k) {
            t += s;
            auto step = r.observe(t, PortState::stuck);
            if (step == Step::give_up) gave_up = true;
            if (step != Step::wait) break;
        }
        if (gave_up) break;
        r.reset_done(t);
        ++resets;
        r.back(t + 2 * s);
        r.back(t + 3 * s);
        t += 5 * s;
    }
    CHECK(gave_up);
    CHECK(resets == 5);
    CHECK(r.gave_up());
    r.back(t);
    CHECK(r.gave_up());
    for (Nanos u = t + s; u < t + 3600 * s; u += 7 * s) CHECK(r.observe(u, PortState::stuck) == Step::wait);
}

TEST_CASE("a hold ends the moment the screen reads again") {
    UsbRecovery r;
    r.observe(0, PortState::stuck);
    r.hold();
    CHECK(r.back(kSec));
    CHECK_FALSE(r.held());
}

TEST_CASE("under a test root the port status comes from a file, and a hub that is not there is named") {
    FakeUsb usb;
    auto r = read_port(k33, usb.paths);
    CHECK(r.state == PortState::unknown);
    CHECK_HAS(r.why, "the USB hub usb3 holding port 3-3 is not there");
    for (const auto& [bits, state] : {std::pair{1, PortState::stuck}, {3, PortState::setting_up}, {0, PortState::empty}}) {
        usb.status("3-3", bits);
        CHECK(read_port(k33, usb.paths).state == state);
    }
    usb.plug("3-3", "");
    CHECK(read_port(k33, usb.paths).state == PortState::enumerated);
    CHECK(UsbPaths().port_status.empty());
    CHECK(usb_paths_under("").devices == "/sys/bus/usb/devices");
}

TEST_CASE("a reset writes unbind then bind, and says so when the hub is not bound again") {
    FakeUsb usb;
    CHECK(reset_hub_of(k33, usb.paths, usb.marker, false).outcome == Outcome::done);
    CHECK(usb.was_reset());
    CHECK(usb.was_bound());
    CHECK_FALSE(usb.has_marker());
    usb.set_bound(false);
    auto r = reset_hub_of(k33, usb.paths, usb.marker, false);
    CHECK(r.outcome == Outcome::failed);
    CHECK_HAS(r.error, "could not be bound again (the kernel did not take it)");
    CHECK_HAS(r.error, "echo 3-0:1.0 > " + usb.bind);
    CHECK(slurp(usb.marker) == "3-0:1.0\n");
}

TEST_CASE("an unbind that fails while the hub stays bound is an error and nothing is bound") {
    FakeUsb usb;
    unlink(usb.unbind.c_str());
    auto r = reset_hub_of(k33, usb.paths, usb.marker, false);
    CHECK(r.outcome == Outcome::failed);
    CHECK(r.error.find("the USB hub 3-0:1.0 could not be reset (cannot open " + usb.unbind) == 0);
    CHECK_FALSE(usb.was_bound());
    CHECK_FALSE(usb.has_marker());
}

TEST_CASE("a careful reset leaves a hub alone that holds anything else, or that it cannot leave a note about") {
    FakeUsb usb;
    usb.plug("4-1", "Elsewhere");
    usb.plug("3-3.1", "Behind the screen");
    CHECK(reset_hub_of(k33, usb.paths, usb.marker, true).outcome == Outcome::done);
    CHECK(usb.was_reset());
    usb.clear();
    const std::string nowhere = usb.dir.path + "/no/such/folder/marker";
    auto r = reset_hub_of(k33, usb.paths, nowhere, true);
    CHECK(r.outcome == Outcome::not_started);
    CHECK(r.error.find("the USB hub 3-0:1.0 was not reset: touch-to-osc could not write " + nowhere) == 0);
    CHECK_FALSE(usb.was_reset());
    CHECK(reset_hub_of(k33, usb.paths, nowhere, false).outcome == Outcome::done);
    usb.clear();
    usb.plug("3-1", "Test Key\x01"
                    "board");
    usb.plug("3-4", "");
    r = reset_hub_of(k33, usb.paths, usb.marker, true);
    CHECK(r.outcome == Outcome::held);
    CHECK(r.others == std::vector<std::string>{"Test Key?board (3-1)", "a USB device (3-4)"});
    CHECK_FALSE(usb.was_reset());
    CHECK(reset_hub_of(k33, usb.paths, usb.marker, false).outcome == Outcome::done);
    CHECK(usb.was_reset());
}

TEST_CASE("a careful reset is refused when what else is on the hub cannot be read") {
    FakeUsb usb;
    usb.paths.devices = usb.dir.path + "/nothing";
    CHECK_FALSE(usb_neighbours(k33, usb.paths));
    auto r = reset_hub_of(k33, usb.paths, usb.marker, true);
    CHECK(r.outcome == Outcome::not_started);
    CHECK(r.error.find("USB bus 3 was not reset by itself: what else is plugged into it could not be read") == 0);
    CHECK_FALSE(usb.was_reset());
}

TEST_CASE("a hub that is not there is not reset and leaves no marker") {
    FakeUsb usb;
    auto r = reset_hub_of(*parse_usb_port("3-1.2"), usb.paths, usb.marker, false);
    CHECK(r.outcome == Outcome::not_started);
    CHECK(r.error.find("the USB hub 3-1:1.0 is not there") == 0);
    CHECK_FALSE(usb.has_marker());
    CHECK_FALSE(usb.was_reset());
}

TEST_CASE("a marker names the hubs that are off, and only its own hub takes one out") {
    FakeUsb usb;
    CHECK(hubs_in_marker(usb.marker).empty());
    CHECK(hubs_in_marker("").empty());
    CHECK(mark_hub("", "3-0:1.0"));
    for (const char* bad : {"../../etc:1.0\n", "3-0:1.0 > /etc/x\n", "", ":1.0\n"}) {
        spill(usb.marker, bad);
        CHECK(hubs_in_marker(usb.marker).empty());
    }
    CHECK(mark_hub(usb.marker, "3-0:1.0"));
    CHECK(mark_hub(usb.marker, "3-1:1.0"));
    CHECK(mark_hub(usb.marker, "3-0:1.0"));
    CHECK(slurp(usb.marker) == "3-0:1.0\n3-1:1.0\n");
    unmark_hub(usb.marker, "3-9:1.0");
    unmark_hub(usb.marker, "3-0:1.0");
    CHECK(slurp(usb.marker) == "3-1:1.0\n");
    unmark_hub(usb.marker, "3-1:1.0");
    CHECK_FALSE(usb.has_marker());
    spill(usb.marker, "3-1:1.0\n");
    CHECK(bind_hub("3-0:1.0", usb.paths, usb.marker));
    CHECK(usb.has_marker());
    CHECK(bind_hub("3-1:1.0", usb.paths, usb.marker));
    CHECK_FALSE(usb.has_marker());
    CHECK_FALSE(usb.was_bound());
}

TEST_CASE("the port the config names is the one that counts, whatever the screen was on before") {
    Care c({screen_config("one", "3-3"), screen_config("two")});
    c.care.set_last_port(0, "3-7");
    c.care.set_last_port(1, "3-7");
    CHECK(c.care.watched_port(0) == "3-3");
    CHECK(c.care.watched_port(1) == "3-7");
}

TEST_CASE("a look at a port that the kernel holds up means that it is still setting something up there") {
    Care c({screen_config("one", "3-3")});
    const std::string status = c.usb.paths.port_status + "/3-3";
    REQUIRE(mkfifo(status.c_str(), 0600) == 0);
    std::thread kernel([&] {
        std::ofstream out(status);
        usleep(300000);
        out << 1;
    });
    c.step();
    kernel.join();
    CHECK(std::string(c.care.port_state(0)) == "being set up");
    unlink(status.c_str());
    c.usb.status("3-3", 1);
    c.step();
    CHECK(std::string(c.care.port_state(0)) == "plugged in but not set up");
}

TEST_CASE("a stuck screen is reset by itself, and the port it was last read on is the one that counts") {
    Care c({screen_config("one")});
    c.seen[0] = {true, true, "3-3"};
    c.step();
    CHECK(c.moved == "0=3-3;");
    CHECK_HAS(c.last(), "one is on USB port 3-3; a USB reset for it resets USB bus 3");
    c.seen[0] = {true, false, ""};
    c.usb.status("3-3", 1);
    c.step();
    CHECK(c.care.watched_port(0) == "3-3");
    CHECK(std::string(c.care.port_state(0)) == "plugged in but not set up");
    CHECK_HAS(c.care.explain(0, "gone"),
              "plugged into USB port 3-3 but the kernel has not set it up; touch-to-osc resets the USB connection by itself (0 resets so far)");
    CHECK(c.care.resets(0) == 0);
    c.step(2);
    CHECK(c.care.resets(0) == 1);
    CHECK_HAS(c.last(), "one: something is plugged into USB port 3-3 but the kernel has not set it up; reset USB bus 3 in ");
    CHECK_HAS(c.last(), "(attempt 1 of 5, nothing else was on it); waiting for the touchscreen to come back");
    c.usb.status("3-3", 3);
    c.step();
    CHECK(c.care.explain(0, "gone") == "gone (the kernel is setting up what is plugged into USB port 3-3)");
    c.usb.status("3-3", 0);
    c.step();
    CHECK(c.care.explain(0, "gone") == "gone (nothing is plugged into USB port 3-3 now)");
    c.seen[0] = {true, true, "3-3"};
    c.step();
    CHECK_HAS(c.last(), "one is back after 1 USB reset");
    CHECK(c.care.explain(0, "") == "");
    CHECK(std::string(c.care.port_state(0)).empty());
}

TEST_CASE("a reset that cannot be started is said once for each screen, and holds until it is unplugged or reads") {
    Care c({screen_config("one", "3-3"), screen_config("two", "4-4"), screen_config("three", "3-4")});
    FakeUsb::make(c.usb.paths.devices + "/4-0:1.0/driver");
    for (const char* port : {"3-3", "4-4", "3-4"}) c.usb.status(port, 1);
    // the note cannot be written over a folder
    FakeUsb::make(c.usb.marker + "/full");
    c.step(120);
    CHECK(c.count("one: the USB hub 3-0:1.0 was not reset") == 1);
    CHECK(c.count("two: the USB hub 4-0:1.0 was not reset") == 1);
    CHECK(c.count("three: the USB hub 3-0:1.0 was not reset") == 1);
    CHECK(c.care.resets(0) == 0);
    CHECK_HAS(c.care.explain(0, ""),
              "could not reset its USB connection by itself (the reasons say why): send /touch/device/one/usb_reset resets it all the same");
    c.seen[0].enabled = false;
    c.step();
    CHECK(c.care.faults(0).empty());
    CHECK(c.care.faults(1).size() == 1);
    CHECK_HAS(c.last(), "one: the screen is turned off, so the USB reset that failed no longer matters");
}

TEST_CASE("a hub with other devices is left alone, a reset someone asks for is done, and the next one has to wait") {
    Care c({screen_config("one", "3-3"), screen_config("two", "3-4"), screen_config("three")});
    c.usb.plug("3-1", "Test Keyboard");
    c.usb.status("3-3", 1);
    c.usb.status("3-4", 3);
    c.step(8);
    CHECK_FALSE(c.usb.was_reset());
    CHECK_HAS(c.last(), "one: something is plugged into USB port 3-3 but the kernel has not set it up; touch-to-osc does not reset USB bus 3 by itself, "
                        "because that would also drop Test Keyboard (3-1)");
    CHECK(c.care.reset_drops(0) == "Every device on USB bus 3 drops for a moment.");
    CHECK(c.care.reset_drops(2) == "Every device on that USB hub drops for a moment.");
    // looking at the port takes until somebody writes into this, and the reset comes after it
    const std::string slow = c.usb.paths.port_status + "/3-3";
    unlink(slow.c_str());
    REQUIRE(mkfifo(slow.c_str(), 0600) == 0);
    c.care.look(c.now, c.seen);
    CHECK(c.care.ask_reset(0, "10.0.0.7", c.now));
    CHECK(c.care.reset_asked());
    CHECK_HAS(c.care.ask_reset(1, "10.0.0.7", c.now).error(), "already running");
    spill(slow, "1\n");
    c.settle();
    CHECK_FALSE(c.care.reset_asked());
    CHECK(c.usb.was_reset());
    CHECK(c.count("one: resetting USB bus 3 as asked by 10.0.0.7; every device on it drops for a moment") == 1);
    CHECK_HAS(c.last(), "one: USB bus 3 reset in ");
    CHECK_HAS(c.last(), "(it also dropped Test Keyboard (3-1)); waiting");
    CHECK_HAS(c.care.ask_reset(1, "10.0.0.7", c.now).error(), "a USB reset was asked for a moment ago; the next one is taken in 1 s");
    CHECK_HAS(c.care.ask_reset(2, "10.0.0.7", c.now).error(), "three has not been seen on a USB port");
    c.now += kSec;
    CHECK(c.care.ask_reset(1, "10.0.0.7", c.now));
    c.settle();
    CHECK(c.care.resets(0) == 1);
    CHECK(c.care.resets(1) == 1);
}

TEST_CASE("a reset counts for every screen on that hub, and for no other") {
    Care c({screen_config("one", "3-3"), screen_config("two", "3-4"), screen_config("far", "4-4")});
    FakeUsb::make(c.usb.paths.devices + "/4-0:1.0/driver");
    for (const char* port : {"3-3", "3-4", "4-4"}) c.usb.status(port, 1);
    c.step(5);
    CHECK(c.care.resets(0) + c.care.resets(1) == 1);
    CHECK(c.care.resets(2) == 1);
    c.step(3);
    CHECK(c.care.resets(0) + c.care.resets(1) == 2);
    CHECK(c.count("(attempt 2 of 5") >= 1);
}

TEST_CASE("a hub a failed reset left unbound is bound again, and a fault ends when its hub is back or gone") {
    Care c({screen_config("one", "3-3")});
    c.usb.status("3-3", 1);
    c.usb.set_bound(false);
    c.step(4);
    REQUIRE(c.care.faults(0).size() == 1);
    CHECK_HAS(c.care.faults(0)[0], "could not be bound again");
    CHECK(c.usb.has_marker());
    // with nothing on the port no reset comes in between
    c.usb.status("3-3", 0);
    c.usb.clear();
    c.step(3);
    CHECK_FALSE(c.usb.was_reset());
    CHECK(c.usb.was_bound());
    c.usb.set_bound(true);
    c.step();
    CHECK(c.care.faults(0).empty());
    CHECK(c.count("one: the USB hub 3-0:1.0 is bound again") == 1);
    CHECK_FALSE(c.usb.has_marker());

    // unplugged with all that was on it, it needs no binding any more
    c.usb.set_bound(false);
    CHECK(c.care.ask_reset(0, "10.0.0.7", c.now));
    c.settle();
    REQUIRE(c.care.faults(0).size() == 1);
    REQUIRE(std::system(("mv " + c.usb.paths.devices + "/3-0:1.0 " + c.usb.paths.devices + "/away").c_str()) == 0);
    c.step();
    CHECK(c.care.faults(0).empty());
    CHECK(c.count("one: the USB hub 3-0:1.0 is gone (unplugged), so its failed reset no longer matters") == 1);
    REQUIRE(std::system(("mv " + c.usb.paths.devices + "/away " + c.usb.paths.devices + "/3-0:1.0").c_str()) == 0);
    c.usb.set_bound(true);
    c.now += 60 * kSec;

    REQUIRE(std::system(("rm -r " + c.usb.paths.devices + "/3-0:1.0").c_str()) == 0);
    CHECK(c.care.ask_reset(0, "10.0.0.7", c.now));
    c.settle();
    REQUIRE(c.care.faults(0).size() == 1);
    CHECK_HAS(c.care.faults(0)[0], "is not there, so there is nothing to reset");
    FakeUsb::make(c.usb.paths.devices + "/3-0:1.0/driver");
    c.step();
    CHECK(c.care.faults(0).empty());
    CHECK(c.count("one: the USB hub 3-0:1.0 is back") == 1);
}

TEST_CASE("a hub left unbound by an earlier run is bound at the start, and a bound or absent one is left alone") {
    for (bool bound : {false, true}) {
        Care c({screen_config("one")});
        spill(c.usb.marker, "3-0:1.0\n");
        c.usb.set_bound(bound);
        std::thread kernel([&] {
            for (int i = 0; i < 500 && !c.usb.was_bound(); ++i) usleep(2000);
            c.usb.set_bound(true);
        });
        c.care.finish_old_reset(c.now);
        REQUIRE(c.care.wait_idle(3 * kSec));
        CHECK(c.usb.was_bound() == !bound);
        if (bound) spill(c.usb.bind, "3-0:1.0");
        kernel.join();
        c.settle();
        CHECK_FALSE(c.usb.has_marker());
        CHECK(c.count("left unbound by a reset cut short when touch-to-osc last stopped; it is bound again") == (bound ? 0 : 1));
        CHECK(c.care.faults().empty());
    }
    Care c({screen_config("one")});
    spill(c.usb.marker, "3-0:1.0\n");
    c.usb.set_bound(false);
    c.care.finish_old_reset(c.now);
    c.settle();
    REQUIRE(c.care.faults().size() == 1);
    CHECK_HAS(c.care.faults()[0], "left unbound by a reset cut short");
    CHECK(c.care.faults(0).empty());
    c.usb.set_bound(true);
    c.step();
    CHECK(c.care.faults().empty());
    CHECK_HAS(c.last(), "the USB hub 3-0:1.0 is bound again");

    Care two({screen_config("one")});
    spill(two.usb.marker, "3-0:1.0\n3-1:1.0\n");
    two.usb.set_bound(false);
    FakeUsb::make(two.usb.paths.devices + "/3-1:1.0");
    two.care.finish_old_reset(two.now);
    two.settle();
    REQUIRE(two.care.faults().size() == 2);
    CHECK_HAS(two.care.faults()[1], "3-1:1.0");
    two.usb.set_bound(true);
    two.step();
    REQUIRE(two.care.faults().size() == 1);
    CHECK_HAS(two.care.faults()[0], "3-1:1.0");
    CHECK(slurp(two.usb.marker) == "3-1:1.0\n");
}

TEST_CASE("another screen in the config forgets the port, and recovery turned off lets go of it") {
    Care c({screen_config("one", "3-3")});
    c.usb.status("3-3", 1);
    c.step(2);
    CHECK(std::string(c.care.port_state(0)) == "plugged in but not set up");
    DeviceConfig off = screen_config("one", "3-3");
    off.usb_recovery = false;
    c.care.config_changed(0, off);
    c.step(5);
    CHECK_FALSE(c.usb.was_reset());
    CHECK(std::string(c.care.port_state(0)).empty());
    c.care.set_last_port(0, "3-7");
    c.care.config_changed(0, screen_config("one", "3-4"));
    CHECK(c.moved == "0=;");
    CHECK(c.care.watched_port(0) == "3-4");
}

TEST_CASE("a reset that waits for its turn is said when it begins, and not begun once the run is ending") {
    for (const bool ending : {false, true}) {
        Care c({screen_config("one", "3-3")});
        // looking at the port takes until somebody writes into this
        const std::string slow = c.usb.paths.port_status + "/3-3";
        REQUIRE(mkfifo(slow.c_str(), 0600) == 0);
        c.care.look(c.now, c.seen);
        CHECK(c.care.ask_reset(0, "10.0.0.7", c.now));
        usleep(50000);
        c.care.collect(c.now);
        CHECK(c.care.reset_asked());
        CHECK_FALSE(c.care.resetting());
        CHECK(c.count("resetting") == 0);
        if (ending) c.care.end();
        spill(slow, "1\n");
        c.settle();
        CHECK_FALSE(c.care.reset_asked());
        CHECK(c.usb.was_reset() == !ending);
        CHECK(c.count("one: resetting USB bus 3 as asked by 10.0.0.7") == (ending ? 0 : 1));
        CHECK(c.care.resets(0) == (ending ? 0 : 1));
    }
}

TEST_CASE("a reset held up in the kernel does not hold up stopping") {
    FakeUsb usb;
    unlink(usb.unbind.c_str());
    REQUIRE(mkfifo(usb.unbind.c_str(), 0600) == 0);
    auto care = std::make_unique<UsbCare>(std::vector<DeviceConfig>{screen_config("one", "3-3")}, "/touch", usb.dir.path, usb.marker,
                                          UsbCare::Hooks{[](size_t, log::Level, const std::string&) {}, [](size_t, const std::string&) {}, [] {}});
    REQUIRE(care->ask_reset(0, "10.0.0.7", kSec));
    CHECK_FALSE(care->wait_idle(100 * kMs));
    const Nanos began = monotonic_ns();
    care.reset();
    CHECK(monotonic_ns() - began < kSec);
    int fd = open(usb.unbind.c_str(), O_RDONLY | O_NONBLOCK);
    usleep(200000);
    if (fd >= 0) close(fd);
}
