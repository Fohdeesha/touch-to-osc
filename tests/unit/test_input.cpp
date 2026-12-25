#include "input/claims.h"
#include "input/probe.h"
#include "input/touch_out.h"

#include "support.h"

#include <arpa/inet.h>
#include <cstring>
#include <linux/input.h>
#include <sys/socket.h>
#include <sys/stat.h>

using namespace tto;

namespace {

NodeInfo screen(int number, const std::string& port, const std::string& usb = "0712:0009", const std::string& serial = "") {
    NodeInfo n;
    n.number = number;
    n.sysname = "event" + std::to_string(number);
    n.usb_port = port;
    n.id = *parse_usb_id(usb);
    n.usb_serial = serial;
    n.traits.direct = n.traits.mt_slots = n.traits.mt_xy = true;
    return n;
}

DeviceConfig device(const std::string& id, const std::string& usb, const std::string& port = "", const std::string& serial = "") {
    DeviceConfig d;
    d.id = d.label = id;
    d.match_usb = parse_usb_id(usb);
    d.match_port = port;
    d.match_serial = serial;
    return d;
}

std::string port_of(const NodeInfo* n) { return n ? n->usb_port : "none"; }

}

TEST_CASE("identical screens are shared out in port order, whoever asks first") {
    const std::vector<DeviceConfig> two = {device("one", "0712:0009"), device("two", "0712:0009")};
    const std::vector<NodeInfo> nodes = {screen(3, "3-10"), screen(4, "3-2")};
    ScreenClaims c(two);
    CHECK(port_of(c.pick(1, nodes)) == "3-10");
    CHECK(port_of(c.pick(0, nodes)) == "3-2");
    REQUIRE(c.claim(1, nodes[0]));
    CHECK(port_of(c.pick(0, nodes)) == "3-2");
    CHECK_FALSE(c.claim(0, nodes[0]));
    REQUIRE(c.claim(0, nodes[1]));
    CHECK(c.claimed("event4"));
    CHECK(c.pick(0, nodes) == nullptr);
    c.release(0);
    CHECK_FALSE(c.claimed("event4"));
}

TEST_CASE("a screen that is read stays where it is, and the device without one takes whichever is free") {
    ScreenClaims c({device("one", "0712:0009"), device("two", "0712:0009")});
    REQUIRE(c.claim(0, screen(5, "3-4")));
    CHECK(c.pick(1, {screen(5, "3-4")}) == nullptr);
    CHECK(port_of(c.pick(1, {screen(5, "3-4"), screen(6, "3-3")})) == "3-3");
    c.release(0);
    CHECK(port_of(c.pick(0, {screen(7, "3-4")})) == "3-4");
    CHECK(c.pick(1, {screen(7, "3-4")}) == nullptr);
    REQUIRE(c.claim(1, screen(7, "3-4")));
    CHECK(port_of(c.pick(0, {screen(7, "3-4"), screen(8, "3-3")})) == "3-3");
}

TEST_CASE("two screens of a model keep their places when both are gone for a moment") {
    const NodeInfo a = screen(1, "3-1"), b = screen(2, "3-2"), again = screen(3, "3-2");
    ScreenClaims c({device("left", "0712:0009"), device("right", "0712:0009")});
    REQUIRE(c.claim(0, a));
    REQUIRE(c.claim(1, b));
    // left's is unplugged, then right lets go of its own for a moment
    c.release(0);
    c.release(1);
    CHECK(c.pick(0, {again}) == nullptr);
    CHECK(port_of(c.pick(1, {again})) == "3-2");
    DeviceConfig right = device("right", "0712:0009");
    right.grab = false;
    c.set_device(1, right);
    CHECK(c.pick(0, {again}) == nullptr);
    c.set_device(1, device("right", "0712:0009", "", "SN"));
    CHECK(port_of(c.pick(0, {again})) == "3-2");

    // the ports of an earlier run count too: at this start left's screen comes up late
    ScreenClaims later({device("left", "0712:0009"), device("right", "0712:0009"), device("any", "0712:0009")});
    later.was_on(0, "3-1");
    later.was_on(1, "3-2");
    CHECK(later.pick(0, {b}) == nullptr);
    CHECK(port_of(later.pick(1, {b})) == "3-2");
    CHECK(port_of(later.pick(0, {b, screen(4, "3-10"), screen(5, "3-9")})) == "3-9");
    CHECK(port_of(later.pick(2, {b, screen(4, "3-10"), screen(5, "3-9")})) == "3-10");
    later.set_device(2, device("any", "0712:0009", "3-2"));
    CHECK(later.pick(1, {b}) == nullptr);
    CHECK(port_of(later.pick(2, {b})) == "3-2");

    // both there at once, and the first device was on the second port
    ScreenClaims crossed({device("left", "0712:0009"), device("right", "0712:0009")});
    crossed.was_on(0, "3-2");
    crossed.was_on(1, "3-1");
    CHECK(port_of(crossed.pick(0, {a, b})) == "3-2");
    CHECK(port_of(crossed.pick(1, {a, b})) == "3-1");
}

TEST_CASE("a device that names a port or a serial gets its screen before one that names only the model") {
    const std::vector<NodeInfo> nodes = {screen(1, "3-1"), screen(2, "3-2", "0712:0009", "SN2"), screen(3, "3-3")};
    ScreenClaims c({device("any", "0712:0009"), device("serial", "0712:0009", "", "SN2"), device("port", "0712:0009", "3-1")});
    CHECK(port_of(c.pick(0, nodes)) == "3-3");
    CHECK(port_of(c.pick(1, nodes)) == "3-2");
    CHECK(port_of(c.pick(2, nodes)) == "3-1");
    CHECK(c.pick(2, {nodes[1], nodes[2]}) == nullptr);
    c.set_device(2, device("port", "0712:0009", "3-3"));
    CHECK(port_of(c.pick(0, nodes)) == "3-1");
    CHECK(c.matching(nodes) == std::vector<int>{3, 1, 1});
    CHECK(c.matching({}) == std::vector<int>{0, 0, 0});
}

TEST_CASE("ports are in order of their numbers") {
    auto before = [](const char* a, const char* b) { return port_order(screen(1, a), screen(2, b)) && !port_order(screen(2, b), screen(1, a)); };
    CHECK(before("3-2", "3-10"));
    CHECK(before("1-9", "3-1"));
    CHECK(before("3-1", "3-1.4"));
    CHECK(before("3-1.4", "3-1.10"));
    CHECK(before("3-3", "3-3"));
}

TEST_CASE("what is a touchscreen and what only looks like one") {
    auto kind = [](std::initializer_list<bool TouchTraits::*> has, std::string* why = nullptr) {
        TouchTraits t;
        for (auto m : has) t.*m = true;
        return touch_kind(t, why);
    };
    using T = TouchTraits;
    CHECK(kind({&T::direct, &T::mt_slots, &T::mt_xy}) == TouchKind::multitouch);
    CHECK(kind({&T::direct, &T::mt_slots, &T::mt_xy, &T::abs_xy, &T::touch}) == TouchKind::multitouch);
    CHECK(kind({&T::direct, &T::abs_xy, &T::touch}) == TouchKind::single);
    // usbtouchscreen does not set the property
    CHECK(kind({&T::abs_xy, &T::touch}) == TouchKind::single);
    CHECK(kind({&T::mt_slots, &T::mt_xy, &T::abs_xy, &T::touch}) == TouchKind::multitouch);
    std::string why;
    // a touchpad, a pen tablet, an absolute mouse, a keyboard
    CHECK(kind({&T::mt_slots, &T::mt_xy, &T::abs_xy, &T::touch, &T::finger_tool, &T::mouse_button}, &why) == TouchKind::none);
    CHECK_HAS(why, "not a direct-touch device");
    CHECK(kind({&T::mt_slots, &T::mt_xy, &T::abs_xy, &T::touch, &T::finger_tool}) == TouchKind::none);
    CHECK(kind({&T::abs_xy, &T::touch, &T::mouse_button}) == TouchKind::none);
    CHECK(kind({&T::abs_xy, &T::touch, &T::pen}) == TouchKind::none);
    CHECK(kind({&T::abs_xy, &T::mouse_button}) == TouchKind::none);
    CHECK(kind({}) == TouchKind::none);
    CHECK(kind({&T::direct, &T::touch}, &why) == TouchKind::none);
    CHECK_HAS(why, "reports no touch positions");
}

TEST_CASE("a capability list is read whatever the length of its words") {
    // BTN_TOUCH is bit 330, as a 64-bit kernel lists it and as a 32-bit program sees it
    CHECK(in_bitmap("400 0 0 0 0 0", BTN_TOUCH, 64));
    CHECK(in_bitmap("400 0 0 0 0 0 0 0 0 0 0", BTN_TOUCH, 32));
    CHECK_FALSE(in_bitmap("400 0 0 0 0 0 0 0 0 0 0", BTN_TOUCH, 64));
    CHECK_FALSE(in_bitmap("400 0 0 0 0 0", BTN_TOUCH - 1, 64));
    CHECK(in_bitmap("2", INPUT_PROP_DIRECT));
    CHECK_FALSE(in_bitmap("0", INPUT_PROP_DIRECT));
    CHECK_FALSE(in_bitmap("", INPUT_PROP_DIRECT));
}

TEST_CASE("the input devices are read from sysfs, with the USB port and serial above them") {
    TempDir dir;
    const std::string usb = dir.path + "/devices/usb3/3-3";
    const std::string input = usb + "/3-3:1.0/input/input7";
    REQUIRE(std::system(("mkdir -p " + input + "/id " + input + "/capabilities " + input + "/event7 " + dir.path + "/class").c_str()) == 0);
    for (const char* f : {"/idVendor", "/busnum", "/devpath"}) spill(usb + f, "x\n");
    spill(usb + "/serial", "S\xc3\xbc\n");
    spill(input + "/name", "Some Screen\n");
    spill(input + "/phys", "usb-0000/input0\n");
    spill(input + "/id/vendor", "0712\n");
    spill(input + "/id/product", "0009\n");
    spill(input + "/properties", "2\n");
    spill(input + "/capabilities/abs", sizeof(long) == 8 ? "260800000000003\n" : "2608000 3\n");
    spill(input + "/capabilities/key", "0\n");
    REQUIRE(symlink(input.c_str(), (input + "/event7/device").c_str()) == 0);
    REQUIRE(symlink((input + "/event7").c_str(), (dir.path + "/class/event7").c_str()) == 0);
    for (const char* other : {"/class/mouse0", "/class/event", "/class/eventx"}) mkdir((dir.path + other).c_str(), 0755);
    auto nodes = scan_nodes(SysPaths{dir.path + "/class", "/dev/input"});
    REQUIRE(nodes.size() == 1);
    const NodeInfo& n = nodes[0];
    CHECK(n.node == "/dev/input/event7");
    CHECK(n.number == 7);
    CHECK(n.name == "Some Screen");
    CHECK(n.port() == "3-3");
    CHECK(usb_identity(n) == "0712:0009 S??");
    CHECK(n.kind() == TouchKind::multitouch);
    CHECK(matches(device("a", "0712:0009", "3-3", "S??"), n));
    CHECK_FALSE(matches(device("a", "0712:0009", "3-4"), n));
    CHECK_FALSE(matches(device("a", "0712:0008"), n));
    CHECK(scan_nodes(SysPaths{dir.path + "/nothing", "/dev/input"}).empty());
}

TEST_CASE("a frame goes to every destination, with 64-bit times for those that take them") {
    int fds[2];
    ReaderLink link;
    DestSet& to = link.dests.back();
    for (int i = 0; i < 2; ++i) {
        fds[i] = socket(AF_INET, SOCK_DGRAM, 0);
        sockaddr_in a = to_sockaddr({"127.0.0.1", 0});
        socklen_t len = sizeof a;
        REQUIRE(bind(fds[i], reinterpret_cast<sockaddr*>(&a), sizeof a) == 0);
        REQUIRE(getsockname(fds[i], reinterpret_cast<sockaddr*>(&a), &len) == 0);
        to.addr[i] = a;
        to.plain[i] = i == 1;
    }
    to.addr[2] = to_sockaddr({"255.255.255.255", 9});
    to.n = 3;
    link.dests.publish();
    OscTouchOut out("/touch", "t", link);
    const TouchEvent events[] = {{Phase::down, 7, 1000, 0, nullptr}, {Phase::cancel, 6, 0, 0, "palm"}};
    const Mapping map(device("t", "0712:0009"), Axis{0, 1000, 0}, Axis{0, 1000, 0});
    out.send(events, 2, map, 41, monotonic_ns());
    CHECK(link.send_drops == 1);
    uint32_t us;
    CHECK(link.latency_us.pop(us));
    for (int i = 0; i < 2; ++i) {
        uint8_t buf[2048];
        ssize_t n = recv(fds[i], buf, sizeof buf, 0);
        REQUIRE(n > 0);
        auto p = osc::decode(buf, size_t(n));
        REQUIRE(p.messages.size() == 2);
        const auto &down = p.messages[0], &cancel = p.messages[1];
        CHECK(down.address == "/touch/t/down");
        REQUIRE(down.args.size() == (i ? 4 : 5));
        CHECK(std::get<float>(down.args[1]) == 1.0f);
        CHECK(std::get<int32_t>(down.args[3]) == 41);
        CHECK(cancel.address == "/touch/t/cancel");
        CHECK(std::get<std::string>(cancel.args[1]) == "palm");
        CHECK(cancel.args.size() == (i ? 3 : 4));
    }
    out.send(events, 1, map, 42, monotonic_ns());
    for (int i = 0; i < 2; ++i) {
        uint8_t buf[2048];
        ssize_t n = recv(fds[i], buf, sizeof buf, 0);
        REQUIRE(n > 0);
        auto p = osc::decode(buf, size_t(n));
        REQUIRE(p.messages.size() == 1);
        CHECK(std::get<int32_t>(p.messages[0].args[3]) == 42);
        close(fds[i]);
    }
    TouchEvent full[kMaxFrameEvents];
    for (auto& e : full) e = {Phase::cancel, INT32_MAX, 0, 0, "device disabled"};
    ReaderLink one;
    one.dests.back().addr[0] = to_sockaddr({"127.0.0.1", 9});
    one.dests.back().n = 1;
    one.dests.publish();
    OscTouchOut("/" + std::string(63, 'p'), std::string(32, 'i'), one).send(full, kMaxFrameEvents, map, INT32_MAX, 0);
    CHECK(one.send_drops == 0);
}
