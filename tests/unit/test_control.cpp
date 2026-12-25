#include "config/kept_file.h"
#include "control/carry_over.h"
#include "control/events.h"
#include "control/host_budgets.h"
#include "control/packets.h"
#include "control/receivers.h"
#include "control/restarter.h"
#include "control/settings_store.h"
#include "control/status_feed.h"
#include "control/wire.h"
#include "core/worker.h"

#include "support.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

using namespace tto;

namespace {

struct Ear {
    UniqueFd fd{socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK, 0)};
    Address at;

    Ear() {
        sockaddr_in a = to_sockaddr({"127.0.0.1", 0});
        socklen_t len = sizeof a;
        REQUIRE(bind(fd.get(), reinterpret_cast<sockaddr*>(&a), sizeof a) == 0);
        REQUIRE(getsockname(fd.get(), reinterpret_cast<sockaddr*>(&a), &len) == 0);
        at = address_of(a);
    }
    std::vector<std::vector<osc::Message>> packets() const {
        std::vector<std::vector<osc::Message>> out;
        uint8_t buf[65536];
        for (ssize_t n; (n = recv(fd.get(), buf, sizeof buf, 0)) > 0;) {
            auto p = osc::decode(buf, size_t(n));
            CHECK(p.unreadable.empty());
            out.push_back(p.messages);
        }
        return out;
    }
    std::vector<osc::Message> messages() const {
        std::vector<osc::Message> out;
        for (auto& p : packets()) out.insert(out.end(), p.begin(), p.end());
        return out;
    }
    std::vector<std::string> addresses() const {
        std::vector<std::string> out;
        for (auto& m : messages()) out.push_back(m.address);
        return out;
    }
};

using Texts = std::vector<std::string>;

Texts addresses(const std::vector<osc::Message>& all) {
    Texts out;
    for (const auto& m : all) out.push_back(m.address);
    return out;
}

std::vector<osc::Message> read(const Bytes& b) { return osc::decode(b.data(), b.size()).messages; }

Texts new_ones(const Receivers& r) {
    Texts out;
    for (const auto& t : r.newcomers()) out.push_back(t.to.text());
    return out;
}

void let_in(Receivers& r) {
    for (const auto& t : r.newcomers()) {
        r.set_greeted(t.to);
        r.set_has_status(t.to);
    }
}

Config two_screens() {
    auto c =
        parse_config("[osc]\nallowed_ips = [\"127.0.0.1\"]\n[[device]]\nid = \"a\"\nmatch_usb = \"1111:2222\"\n[[device]]\nid = \"b\"\nmatch_port = \"3-4\"\n",
                     "test", "test");
    REQUIRE_MESSAGE(c.ok(), c.error());
    return *c;
}

}

TEST_CASE("wire: a pattern fits the addresses it stands for and no others") {
    CHECK(fits({"device", "screen", "usb_reset"}, "device/*/usb_reset"));
    CHECK_FALSE(fits({"device", "screen"}, "device/*/usb_reset"));
    CHECK_FALSE(fits({"device", "screen", "usb_reset", "x"}, "device/*/usb_reset"));
    CHECK_FALSE(fits({"devices", "screen", "usb_reset"}, "device/*/usb_reset"));
    CHECK(fits({"ping"}, "ping"));
}

TEST_CASE("wire: only what touch-to-osc alone sends counts as sent back") {
    for (const char* a : {"alive",
                          "bye",
                          "event",
                          "error",
                          "reply",
                          "here",
                          "pong",
                          "status_gen",
                          "screen/down",
                          "screen/move",
                          "screen/up",
                          "screen/cancel",
                          "device/screen/active",
                          "device/screen/calibration/touch",
                          "device/screen/calibration/fitted",
                          "describe/item",
                          "describe/done",
                          "identified",
                          "subscribed",
                          "unsubscribed"})
        CHECK_MESSAGE(is_only_sent(a), a);
    // a setting is reported at the address it is set at, so these two could be either
    for (const char* a : {"device/screen/rotation", "log_level", "ping", "subscribe", "request", "describe", "status/send", "device/screen/calibration",
                          "device/screen/calibration/fit", "alive/x", "down", ""})
        CHECK_MESSAGE(!is_only_sent(a), a);
}

TEST_CASE("wire: numbers in any type that can hold them") {
    CHECK(whole_number(int32_t(-5)) == -5);
    CHECK(whole_number(int64_t(1) << 40) == int64_t(1) << 40);
    CHECK(whole_number(90.0f) == 90);
    CHECK(whole_number(90.0) == 90);
    CHECK_FALSE(whole_number(90.5f));
    CHECK_FALSE(whole_number(NAN));
    CHECK_FALSE(whole_number(INFINITY));
    CHECK_FALSE(whole_number(1e300));
    CHECK_FALSE(whole_number(std::string("90")));
    CHECK(number(1.5) == 1.5);
    CHECK_FALSE(number(double(INFINITY)));
    CHECK_FALSE(number(std::string("1.5")));
}

TEST_CASE("wire: a command's arguments become the setting's value, or say what is wrong") {
    const auto& all = device_settings();
    auto read = [&](const char* name, const Args& args) { return read_setting(args, *find_setting(all, name)); };
    CHECK(read("rotation", {int32_t(90)})->whole() == 90);
    CHECK(read("rotation", {90.0f})->whole() == 90);
    CHECK(read("rotation", {int32_t(45)}).error() == "rotation must be 0, 90, 180 or 270");
    CHECK(read("rotation", {std::string("90")}).error() == "rotation needs one whole number");
    CHECK(read("rotation", {}).error() == "rotation needs one whole number");
    CHECK(read("rotation", {int32_t(90), int32_t(90)}).error() == "rotation needs one whole number");
    CHECK(read("enabled", {int32_t(1)})->flag());
    CHECK(read("enabled", {int32_t(2)}).error() == "enabled needs 0 or 1");
    CHECK(read("aspect", {int32_t(2)})->number() == 2.0);
    CHECK(read("aspect", {std::string("wide")}).error() == "aspect needs one number");
    CHECK(read("calibration", {})->numbers().empty());
    CHECK(read("calibration", {1.0, 0.0, 0.0, 0.0, 1.0, int32_t(0)})->numbers().size() == 6);
    CHECK_HAS(read("calibration", {std::string("none")}).error(), "calibration takes numbers only");
    CHECK(read("label", {std::string("x")})->text() == "x");
    CHECK(read("label", {int32_t(5)}).error() == "label needs one string");
    CHECK(read("label", {std::string(65, 'x')}).error() == "label is too long (at most 64 characters)");
    CHECK(read("label", {std::string("\xc3\xb6")}).error() == "label may only use printable ASCII characters");
}

TEST_CASE("wire: a value goes out as OSC and reads well in an event") {
    CHECK(as_args(Value(true)) == Args{int32_t(1)});
    CHECK(as_args(Value(270)) == Args{int32_t(270)});
    CHECK(as_args(Value(1.5)) == Args{1.5f});
    CHECK(as_args(Value(Numbers{1, 2})) == Args{1.0f, 2.0f});
    CHECK(as_args(Value(Numbers{})).empty());
    CHECK(as_args(Value("xy")) == Args{std::string("xy")});
    CHECK(as_said(Value(false)) == "0");
    CHECK(as_said(Value(Numbers{1, 0.5})) == "1 0.5");
    CHECK(as_said(Value(Numbers{})) == "none");
    CHECK(as_said(Value("")) == "\"\"");
}

TEST_CASE("packets: as few as hold everything in order, none larger than a frame unless one group is") {
    std::vector<Group> groups;
    for (int i = 0; i < 40; ++i) groups.push_back({{"/touch/x" + std::to_string(i), {std::string(80, 'x')}}});
    groups.push_back({{"/touch/big1", {std::string(900, 'x')}}, {"/touch/big2", {std::string(900, 'x')}}});
    groups.push_back({{"/touch/last", {}}});
    int number = 0;
    const auto out = packets(groups, false, [&] { return osc::Message{"/touch/status_gen", {int32_t(++number)}}; });
    size_t next = 0;
    REQUIRE(out.size() > 3);
    for (size_t i = 0; i < out.size(); ++i) {
        const auto msgs = read(out[i]);
        REQUIRE(msgs.size() > 1);
        CHECK(msgs[0].address == "/touch/status_gen");
        CHECK(std::get<int32_t>(msgs[0].args[0]) == int32_t(i + 1));
        const bool big = msgs[1].address == "/touch/big1";
        if (big) CHECK(msgs.size() == 3);
        else CHECK(out[i].size() <= 1200);
        for (size_t k = 1; k < msgs.size() && !big; ++k, ++next) CHECK(msgs[k].address == (next < 40 ? "/touch/x" + std::to_string(next) : "/touch/last"));
    }
    CHECK(next == 41);
    CHECK(read(out.back()).back().address == "/touch/last");
    CHECK(packets({}).empty());
}

TEST_CASE("packets: strings go out in ASCII, and a plain receiver gets no 64-bit number") {
    const osc::Message m{"/touch/x", {std::string("b\xc3\xbc"), int64_t(5), INT64_MAX, INT64_MIN, 1.5f}};
    const auto usual = read(packet(m)), plain = read(packet(m, true));
    CHECK(usual[0].args == Args{std::string("b??"), int64_t(5), INT64_MAX, INT64_MIN, 1.5f});
    CHECK(plain[0].args == Args{std::string("b??"), int32_t(5), int32_t(INT32_MAX), int32_t(INT32_MIN), 1.5f});
    CHECK(read(packets({{m}}, true)[0])[0].args == plain[0].args);
}

TEST_CASE("a budget for each host") {
    HostBudgets b(kSec);
    CHECK(b.take("a", kSec));
    CHECK(b.take("b", kSec));
    CHECK_FALSE(b.take("a", kSec + kMs));
    CHECK(b.take("a", 2 * kSec));
    HostBudgets many(10 * kSec);
    int taken = 0;
    for (int i = 0; i < 5000; ++i) taken += many.take(std::to_string(i), kSec) ? 1 : 0;
    CHECK(taken == 1024);
    CHECK(many.take("later", 20 * kSec));
}

TEST_CASE("receivers: one address that is saved and holds a lease is one receiver with what either asks for") {
    Receivers r({{{"127.0.0.1", 5000}, true, false, true}});
    CHECK(r.all().size() == 1);
    CHECK_FALSE(r.any_wants_status());
    CHECK(r.subscribe({"127.0.0.1", 5000}, 10, kSec, {false, true, false}) == Leases::Outcome::added);
    REQUIRE(r.all().size() == 1);
    CHECK(r.all()[0].wants == Wants{true, true, true});
    CHECK(r.unsubscribe({"127.0.0.1", 5000}));
    REQUIRE(r.all().size() == 1);
    CHECK(r.all()[0].wants == Wants{true, false, true});
}

TEST_CASE("receivers: one is new until it had an alive, and the whole status if it wants it") {
    Receivers r({{{"127.0.0.1", 5000}, true, false, false}});
    CHECK(new_ones(r) == Texts{"127.0.0.1:5000"});
    CHECK(new_ones(r) == Texts{"127.0.0.1:5000"});
    r.set_greeted({"127.0.0.1", 5000});
    CHECK(new_ones(r).empty());
    r.subscribe({"127.0.0.1", 5001}, 10, kSec, {true, false, false});
    CHECK(new_ones(r) == Texts{"127.0.0.1:5001"});
    let_in(r);
    r.subscribe({"127.0.0.1", 5001}, 10, kSec, {true, false, true});
    CHECK(new_ones(r).empty());
    r.subscribe({"127.0.0.1", 5001}, 10, kSec, {true, true, true});
    CHECK(new_ones(r) == Texts{"127.0.0.1:5001"});
    r.set_greeted({"127.0.0.1", 5001});
    CHECK(new_ones(r) == Texts{"127.0.0.1:5001"});
    let_in(r);
    r.subscribe({"127.0.0.1", 5001}, 10, kSec, {});
    CHECK(new_ones(r).empty());
    r.subscribe({"127.0.0.1", 5002}, 10, kSec, {});
    r.unsubscribe({"127.0.0.1", 5002});
    CHECK(new_ones(r).empty());
    CHECK(r.expire(12 * kSec).size() == 1);
    r.subscribe({"127.0.0.1", 5000}, 10, 13 * kSec, {});
    REQUIRE(new_ones(r) == Texts{"127.0.0.1:5000"});
    CHECK(r.newcomers()[0].wants == Wants{});
    let_in(r);
    CHECK(r.expire(30 * kSec).size() == 1);
    CHECK(new_ones(r).empty());
    // it asks for no more than the destination there gets, but may be another program than the one that had the alive
    r.subscribe({"127.0.0.1", 5000}, 10, 31 * kSec, {true, false, false});
    CHECK(new_ones(r) == Texts{"127.0.0.1:5000"});
}

TEST_CASE("receivers: those that want touches get them once they had an alive") {
    Receivers r({{{"10.0.0.1", 5000}, true, false, true}, {{"10.0.0.2", 5000}, false, true, false}, {{"10.0.0.3", 5000}, true, true, false}});
    DestSet d;
    d.n = 7;
    r.fill(d);
    CHECK(d.n == 0);
    r.set_greeted({"10.0.0.3", 5000});
    r.fill(d);
    REQUIRE(d.n == 1);
    CHECK(address_of(d.addr[0]).text() == "10.0.0.3:5000");
    let_in(r);
    r.fill(d);
    REQUIRE(d.n == 2);
    CHECK(address_of(d.addr[0]).text() == "10.0.0.1:5000");
    CHECK(d.plain[0]);
    CHECK(address_of(d.addr[1]).text() == "10.0.0.3:5000");
    CHECK_FALSE(d.plain[1]);
}

TEST_CASE("receivers: a result goes to those who want the status and to the host that asked, once each") {
    Ear status, touches, asker, other;
    Receivers r({{status.at, true, true, false}, {touches.at, true, false, false}});
    r.tell({"/touch/x", {}});
    CHECK(status.addresses() == Texts{"/touch/x"});
    CHECK(touches.addresses().empty());
    r.tell({"/touch/y", {}}, &asker.at);
    CHECK(status.addresses() == Texts{"/touch/y"});
    CHECK(asker.addresses() == Texts{"/touch/y"});
    CHECK(touches.addresses().empty());
    r.tell({"/touch/z", {}}, &status.at);
    CHECK(status.addresses() == Texts{"/touch/z"});
    r.subscribe(other.at, 10, kSec, {});
    r.answer(asker.at, {"/touch/pong", {}});
    CHECK(asker.addresses() == Texts{"/touch/pong"});
    CHECK(other.addresses() == Texts{"/touch/pong"});
    CHECK(status.addresses().empty());
}

TEST_CASE("receivers: one that cannot be reached fails, says so sparingly and works again") {
    // no route leads there, on any machine
    Receivers r({{{"255.255.255.255", 5000}, true, true, false}});
    std::vector<std::string> said;
    auto say = [&](const std::string& s) { said.push_back(s); };
    r.tell({"/touch/x", {}});
    r.tell({"/touch/x", {}});
    CHECK(r.is_failing({"255.255.255.255", 5000}));
    REQUIRE(r.failures().size() == 1);
    CHECK_HAS(r.failures()[0], "255.255.255.255:5000 fails: ");
    r.report_failures(kSec, say);
    REQUIRE(said.size() == 1);
    CHECK_HAS(said[0], "255.255.255.255:5000 failing: ");
    CHECK_HAS(said[0], "(2 sends)");
    r.report_failures(20 * kSec, say);
    CHECK(said.size() == 1);
    r.set_destinations({});
    CHECK(r.failures().empty());
}

TEST_CASE("status feed: the changes are numbered, and everything goes at once to one that asks") {
    Ear first, second;
    Receivers r({{first.at, false, true, false}});
    StatusFeed feed(r, "/touch/status_gen");
    auto part = [](const std::string& address, int32_t v, bool health = false) { return StatusPart{{{address, {v}}}, health}; };
    std::vector<StatusPart> now{part("/touch/a", 1), part("/touch/h1", 1, true), part("/touch/h2", 1, true)};

    feed.send_all_to(r.newcomers(), true, now);
    let_in(r);
    CHECK(first.addresses() == Texts{"/touch/status_gen", "/touch/a", "/touch/h1", "/touch/h2"});
    feed.send_changes(now, false);
    CHECK(first.addresses().empty());
    const int32_t before = feed.number();

    now[0] = part("/touch/a", 2);
    feed.send_changes(now, false);
    auto got = first.messages();
    CHECK(addresses(got) == Texts{"/touch/status_gen", "/touch/a"});
    CHECK(got[0].args == Args{int32_t(before + 1)});

    now[2] = part("/touch/h2", 2, true);
    feed.send_changes(now, false);
    CHECK(first.addresses() == Texts{"/touch/status_gen", "/touch/h1", "/touch/h2"});
    feed.send_changes(now, true);
    CHECK(first.addresses().size() == 4);

    now[0] = part("/touch/a", 3);
    r.subscribe(second.at, 10, kSec, {false, true, false});
    feed.send_all_to(r.newcomers(), true, now);
    CHECK(first.addresses() == Texts{"/touch/status_gen", "/touch/a"});
    got = second.messages();
    CHECK(addresses(got) == Texts{"/touch/status_gen", "/touch/a", "/touch/h1", "/touch/h2"});
    CHECK(got[0].args == Args{feed.number()});
}

TEST_CASE("status feed: numbers go on from the largest at 1") {
    CHECK(next_number(1) == 2);
    CHECK(next_number(INT32_MAX) == 1);
}

TEST_CASE("events: ten in a row, then the rest in one line") {
    Ear ear;
    Receivers r({{ear.at, false, true, false}});
    Events e(r, "/touch/event");
    for (int i = 0; i < 25; ++i) e.say("a/device", log::Level::warning, "device", "it happened", "a");
    e.say("b/device", log::Level::notice, "device", "elsewhere", "b");
    auto got = ear.messages();
    REQUIRE(got.size() == 11);
    CHECK(got[0].args == Args{std::string("device"), std::string("it happened"), std::string("warning"), std::string("a")});
    CHECK(got[10].args == Args{std::string("device"), std::string("elsewhere"), std::string("notice"), std::string("b")});
    e.report_held_back(monotonic_ns());
    CHECK(ear.messages().empty());
    e.report_held_back(monotonic_ns() + 2 * kSec);
    got = ear.messages();
    REQUIRE(got.size() == 1);
    CHECK_HAS(std::get<std::string>(got[0].args[1]), "15 more \"device\" events (a/device) came too fast");
}

TEST_CASE("carry over: leases with what they want, the restarts left and the request with its answer") {
    CarryOver c;
    c.leases = {{{"10.0.0.1", 9000}, 12, {true, false, true}}, {{"10.0.0.2", 9001}, 60, {false, true, false}}};
    c.restarts = {3.5, 5 * kSec};
    c.request = CarryOver::Request{{"10.0.0.3", 9002}, -7, {0, 1, 255}, "restarting to apply it"};
    c.put();
    const CarryOver got = CarryOver::take(10 * kSec);
    REQUIRE(got.leases.size() == 2);
    CHECK(got.leases[0].to.text() == "10.0.0.1:9000");
    CHECK(got.leases[0].seconds == 12);
    CHECK(got.leases[0].wants == Wants{true, false, true});
    CHECK(got.leases[1].wants == Wants{false, true, false});
    CHECK(got.restarts.tokens == doctest::Approx(3.5));
    CHECK(got.restarts.at == 5 * kSec);
    REQUIRE(got.request);
    CHECK(got.request->from.text() == "10.0.0.3:9002");
    CHECK(got.request->seq == -7);
    CHECK(got.request->command == std::vector<uint8_t>{0, 1, 255});
    CHECK(got.request->note == "restarting to apply it");
    const CarryOver again = CarryOver::take(10 * kSec);
    CHECK(again.leases.empty());
    CHECK_FALSE(again.request);
    CHECK(again.restarts.at == 0);
}

TEST_CASE("carry over: from a version that did not say what a lease wants, and from nonsense") {
    setenv("TTO_LEASES", "10.0.0.1:9000:12;nonsense;10.0.0.2:0:5;10.0.0.3:9000:61;10.0.0.4:9000:0;10.0.0.5:9000:5:x;10.0.0.6:9000:5:s", 1);
    setenv("TTO_RESTARTS", "9999999999:5", 1);
    setenv("TTO_RESTARTED_BY", "10.0.0.1:9000:5:0102", 1);
    CarryOver got = CarryOver::take(10 * kSec);
    REQUIRE(got.leases.size() == 2);
    CHECK(got.leases[0].wants == Wants{});
    CHECK(got.leases[1].wants == Wants{false, true, false});
    CHECK(got.restarts.at == 0);
    REQUIRE(got.request);
    CHECK(got.request->command == std::vector<uint8_t>{1, 2});
    CHECK(got.request->note.empty());
    for (const char* bad : {"", ":", "10.0.0.1:9000:5", "10.0.0.1:x:5:01", "10.0.0.1:9000:99999999999:01"}) {
        setenv("TTO_RESTARTED_BY", bad, 1);
        CHECK_MESSAGE(!CarryOver::take(10 * kSec).request, bad);
    }
}

namespace {

struct RestartTest {
    TempDir dir;
    std::string config = dir.path + "/config.toml", settings = dir.path + "/settings.toml", program = dir.path + "/program";
    Worker files{"files"};
    Restarter restarter{config, program, files, [] {}};

    RestartTest() {
        write_config("127.0.0.1:19480", settings);
        install("exit 0");
    }
    void write_config(const std::string& listen, const std::string& settings_path) const {
        spill(config, "[osc]\nlisten = \"" + listen + "\"\nallowed_ips = [\"127.0.0.1\"]\n[paths]\nsettings = \"" + settings_path +
                          "\"\n[[device]]\nid = \"a\"\nmatch_port = \"3-4\"\n");
    }
    void install(const std::string& script) const {
        spill(program, "#!/bin/sh\n" + script + "\n");
        REQUIRE(chmod(program.c_str(), 0755) == 0);
    }
    Restarter::Plan plan(const std::string& text = "", bool save = false) const { return {{"127.0.0.1", 19480}, settings, text, save}; }
    Restarter::Outcome run(const Restarter::Plan& p) {
        const Nanos now = monotonic_ns();
        Status s = restarter.begin(p, now);
        REQUIRE_MESSAGE(s.ok(), s.error());
        CHECK(restarter.under_way());
        for (int i = 0; i < 1000; ++i) {
            if (auto o = restarter.outcome(now)) {
                CHECK_FALSE(restarter.under_way());
                return *o;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        FAIL("the checks never ended");
        return {};
    }
};

}

TEST_CASE("restarter: everything good, and the settings saved first") {
    RestartTest t;
    CHECK(t.run(t.plan()).status.ok());
    CHECK(slurp(t.settings).empty());
    const auto o = t.run(t.plan("log_level = \"debug\"\n", true));
    CHECK(o.status.ok());
    CHECK(slurp(t.settings) == "log_level = \"debug\"\n");
    CHECK(t.run(t.plan("", true)).status.ok());
    struct stat st{};
    CHECK(stat(t.settings.c_str(), &st) != 0);
    t.install("exit 5");
    CHECK(t.run(t.plan()).status.ok());
}

TEST_CASE("restarter: what would not come back is not restarted, and nothing is saved then") {
    RestartTest t;
    t.install("echo 'config: no'; echo more; exit 2");
    auto o = t.run(t.plan("log_level = \"debug\"\n", true));
    CHECK_HAS(o.status.error(), "the installed version (" + t.program + ") would not start with " + t.config + ": config: no");
    CHECK_FALSE(o.touched_settings);
    CHECK(slurp(t.settings).empty());
    spill(t.program, "not a program");
    CHECK_HAS(t.run(t.plan()).status.error(), "could not check");
    t.install("exit 0");
    spill(t.config, "nonsense");
    CHECK_HAS(t.run(t.plan()).status.error(), "at a restart its config file would be refused (" + t.config);
}

TEST_CASE("restarter: the port it would listen on is tried, whether the config or a saved setting names it") {
    RestartTest t;
    Ear busy;
    auto o = t.run(t.plan("listen = \"" + busy.at.text() + "\"\n", true));
    CHECK_HAS(o.status.error(), "it would listen on UDP " + busy.at.text() + ", which cannot be used (Address already in use)");
    CHECK(o.status.error().find("change osc.listen") == std::string::npos);
    spill(t.config, "[osc]\nlisten = \"" + busy.at.text() + "\"\nallowed_ips = [\"127.0.0.1\"]\n[[device]]\nid = \"a\"\nmatch_port = \"3-4\"\n");
    CHECK_HAS(t.run(t.plan()).status.error(), "change osc.listen in " + t.config);
    o = t.run(t.plan("listen = \"127.0.0.1:19481\"\n[config_values]\nlisten = \"127.0.0.1:19480\"\n"));
    CHECK_HAS(o.status.error(), busy.at.text());
}

TEST_CASE("restarter: a save that fails is told from one that was never begun") {
    RestartTest t;
    t.settings = t.dir.path + "/no/such/folder/settings.toml";
    t.write_config("127.0.0.1:19480", t.settings);
    const auto o = t.run(t.plan("log_level = \"debug\"\n", true));
    CHECK_HAS(o.status.error(), "saving it to " + t.settings + " failed");
    CHECK(o.touched_settings);
}

TEST_CASE("restarter: one that is given up saves nothing it has not begun to save") {
    RestartTest t;
    CHECK_FALSE(t.restarter.give_up());
    std::atomic<bool> go{false};
    t.files.add([&] {
        while (!go) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    });
    REQUIRE(t.restarter.begin(t.plan("log_level = \"debug\"\n", true), kSec).ok());
    CHECK_FALSE(t.restarter.give_up());
    CHECK_FALSE(t.restarter.under_way());
    go = true;
    CHECK(t.files.wait_idle(5 * kSec));
    CHECK(slurp(t.settings).empty());

    // one that is stuck in its save has begun: whoever gives it up has to see to the file
    const std::string half = t.settings + ".tmp." + std::to_string(getpid()), checked = t.dir.path + "/checked";
    REQUIRE(mkfifo(half.c_str(), 0600) == 0);
    t.install("echo yes > " + checked);
    REQUIRE(t.restarter.begin(t.plan("log_level = \"debug\"\n", true), kSec).ok());
    for (int i = 0; i < 2000 && slurp(checked).empty(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(t.restarter.give_up());
    const UniqueFd reader(open(half.c_str(), O_RDONLY | O_NONBLOCK));
    CHECK(t.files.wait_idle(5 * kSec));
}

TEST_CASE("restarter: settings the next start would not find are not saved for it") {
    RestartTest t;
    const std::string elsewhere = t.dir.path + "/elsewhere.toml";
    t.write_config("127.0.0.1:19480", elsewhere);
    const auto o = t.run(t.plan("log_level = \"debug\"\n", true));
    CHECK_HAS(o.status.error(), "paths.settings in " + t.config + " is " + elsewhere + " by now");
    CHECK_FALSE(o.touched_settings);
    CHECK(slurp(t.settings).empty());
    CHECK(t.run(t.plan()).status.ok());
    spill(elsewhere, "listen = \"192.0.2.1:19480\"\n");
    CHECK_HAS(t.run(t.plan()).status.error(), "at a restart it would listen on UDP 192.0.2.1:19480, which cannot be used");
}

TEST_CASE("restarter: it does not wait for ever, and what comes late saves nothing") {
    RestartTest t;
    t.install("sleep 1.5");
    const Nanos now = monotonic_ns();
    REQUIRE(t.restarter.begin(t.plan("log_level = \"debug\"\n", true), now).ok());
    CHECK_FALSE(t.restarter.outcome(now + 4 * kSec));
    const auto o = t.restarter.outcome(now + 6 * kSec);
    REQUIRE(o);
    CHECK_HAS(o->status.error(), "did not finish in time");
    CHECK_FALSE(t.restarter.under_way());
    CHECK(t.files.wait_idle(5 * kSec));
    CHECK(slurp(t.settings).empty());
}

TEST_CASE("restarter: ten in a row, then one every 30 s, whatever came of them") {
    RestartTest t;
    t.install("exit 2");
    const Nanos now = 1000 * kSec;
    for (int i = 0; i < 10; ++i) {
        REQUIRE(t.restarter.begin(t.plan(), now).ok());
        CHECK(t.files.wait_idle(5 * kSec));
        CHECK(t.restarter.outcome(now));
    }
    CHECK_HAS(t.restarter.begin(t.plan(), now).error(), "asked to restart 10 times in a few minutes and takes the next restart in 30 s");
    CHECK_FALSE(t.restarter.under_way());
    CHECK(t.restarter.begin(t.plan(), now + 30 * kSec).ok());
    CHECK(t.files.wait_idle(5 * kSec));
}

TEST_CASE("kept file: written a moment after a change, at most once a second, and once more when that is news") {
    TempDir dir;
    Worker files("files");
    FileWriter writer(files);
    std::optional<std::string> contents = "one";
    std::vector<std::string> said;
    KeptFile f(dir.path + "/f", {"saving it to", "it is lost"}, writer, [&] { return contents; }, [&](log::Level, const std::string& s) { said.push_back(s); });
    auto settle = [&](Nanos now) {
        CHECK(files.wait_idle(5 * kSec));
        for (const auto& o : writer.outcomes()) f.written(o, now);
    };
    Nanos now = 100 * kSec;
    f.changed(now);
    settle(now);
    CHECK(slurp(f.path()).empty());
    CHECK(f.is_dirty());
    f.tick(now + 300 * kMs);
    settle(now);
    CHECK(slurp(f.path()) == "one");
    CHECK_FALSE(f.is_dirty());
    contents = "two";
    f.changed(now + 400 * kMs, true);
    settle(now);
    CHECK(slurp(f.path()) == "one");
    f.tick(now + 1300 * kMs);
    settle(now);
    CHECK(slurp(f.path()) == "two");
    contents = "three";
    f.changed(now + 5 * kSec, true);
    settle(now);
    CHECK(slurp(f.path()) == "three");
    contents.reset();
    f.changed(now + 10 * kSec);
    f.flush();
    settle(now);
    struct stat st{};
    CHECK(stat(f.path().c_str(), &st) != 0);
    CHECK(said.empty());
}

TEST_CASE("kept file: a failure is said once and when it changes, kept in the health and tried again") {
    TempDir dir;
    Worker files("files");
    FileWriter writer(files);
    std::vector<std::string> said;
    const std::string folder = dir.path + "/later";
    KeptFile f(
        folder + "/f", {"saving it to", "it is lost"}, writer, [] { return std::optional<std::string>("x"); },
        [&](log::Level, const std::string& s) { said.push_back(s); });
    auto settle = [&](Nanos now) {
        CHECK(files.wait_idle(5 * kSec));
        for (const auto& o : writer.outcomes()) f.written(o, now);
    };
    Nanos now = 100 * kSec;
    f.changed(now, true);
    settle(now);
    REQUIRE(said.size() == 1);
    CHECK_HAS(said[0], "saving it to " + f.path() + " failed (");
    CHECK_HAS(said[0], "it is lost; trying again every 10 s");
    CHECK(f.problem(now) == said[0]);
    f.tick(now + 9 * kSec);
    settle(now);
    CHECK(said.size() == 1);
    f.tick(now + 10 * kSec);
    settle(now + 10 * kSec);
    CHECK(said.size() == 1);
    REQUIRE(mkdir(folder.c_str(), 0755) == 0);
    f.tick(now + 20 * kSec);
    settle(now + 20 * kSec);
    REQUIRE(said.size() == 2);
    CHECK_HAS(said[1], "works again");
    CHECK(f.problem(now).empty());
    CHECK(slurp(f.path()) == "x");
}

TEST_CASE("kept file: a disk that hangs is said while it hangs") {
    TempDir dir;
    Worker files("files");
    FileWriter writer(files);
    KeptFile f(
        dir.path + "/pipe", {"saving it to", "it is lost"}, writer, [] { return std::optional<std::string>("x"); }, [](log::Level, const std::string&) {});
    std::atomic<bool> go{false};
    files.add([&] {
        while (!go) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    });
    const Nanos now = monotonic_ns();
    f.changed(now, true);
    CHECK(f.problem(now + kSec).empty());
    CHECK(f.problem(now + 6 * kSec) == "saving it to " + f.path() + " does not get done: the disk is slow or stuck");
    f.changed(now + 4 * kSec, true);
    f.tick(now + 4 * kSec);
    CHECK_FALSE(f.problem(now + 6 * kSec).empty());
    go = true;
    CHECK(files.wait_idle(5 * kSec));
    CHECK(f.problem(now + 60 * kSec).empty());
}

TEST_CASE("a write that cannot go anywhere but the state folder says where it can") {
    CHECK_HAS(where_it_can_write(err("x", EROFS)), "/var/lib/touch-to-osc");
    CHECK(where_it_can_write(err("x", EACCES)).empty());
}

namespace {

struct StoreTest {
    TempDir dir;
    std::string config_path = dir.path + "/config.toml";
    Config file = two_screens();
    Worker files{"files"};
    FileWriter writer{files};
    std::optional<SettingsStore> s;

    explicit StoreTest(SavedSettings saved = {}) {
        file.paths.settings = dir.path + "/settings.toml";
        s.emplace(file, std::move(saved), config_path, writer, [](log::Level, const std::string&) {});
    }
    void settle() {
        CHECK(files.wait_idle(5 * kSec));
        for (const auto& o : writer.outcomes()) s->written(o, monotonic_ns());
    }
    Overrides with(const std::string& id, const char* name, const Value& v) const {
        Overrides o = s->overrides();
        o.devices[id].insert_or_assign(name, v);
        return o;
    }
};

}

TEST_CASE("settings store: a change is worked out before it is taken, then saved") {
    StoreTest t;
    auto c = t.s->plan(t.with("a", "rotation", Value(90)), "127.0.0.1");
    REQUIRE_MESSAGE(c.ok(), c.error());
    CHECK_FALSE(c->changes_nothing);
    CHECK_FALSE(c->needs_restart);
    CHECK(t.s->now().devices[0].rotation == 0);
    t.s->take(*c, monotonic_ns());
    CHECK(t.s->now().devices[0].rotation == 90);
    CHECK(t.s->as_listed("a").rotation == 0);
    CHECK(t.s->file_in_use().empty());
    t.s->store().flush();
    t.settle();
    CHECK(t.s->file_in_use() == t.file.paths.settings);
    CHECK_HAS(slurp(t.file.paths.settings), "rotation = 90");
    CHECK(slurp(t.file.paths.settings) == t.s->text_now());
    CHECK(t.s->plan(t.with("a", "rotation", Value(90)), "127.0.0.1")->changes_nothing);
    c = t.s->plan(t.with("a", "rotation", Value(0)), "127.0.0.1");
    REQUIRE(c.ok());
    CHECK(t.s->text_with(*c).empty());
    t.s->take(*c, monotonic_ns());
    t.s->store().flush();
    t.settle();
    CHECK(slurp(t.file.paths.settings).empty());
    CHECK(t.s->file_in_use().empty());
}

TEST_CASE("settings store: what touch-to-osc could not run with is refused") {
    StoreTest t;
    auto why = [&](const Overrides& o, const char* asker = "127.0.0.1") { return t.s->plan(o, asker).error(); };
    CHECK(why(t.with("b", "match_port", Value(""))) == "device b would match nothing: it needs a usb id or a port");
    Overrides o;
    o.devices_removed = {"a", "b"};
    CHECK(why(o) == "that would leave no device");
    o = Overrides();
    o.allowed_removed = {"127.0.0.1"};
    CHECK(why(o) == "this would lock out every host: at least one must stay allowed");
    o.allowed_added = {"10.0.0.1"};
    CHECK(why(o) == "this would lock out 127.0.0.1, the host sending this command");
    CHECK(t.s->plan(o, "10.0.0.1").ok());
    o = Overrides();
    o.destinations_added = {{{"127.0.0.1", 9999}, true, true, false}};
    t.s->take(*t.s->plan(o, "127.0.0.1"), monotonic_ns());
    o.global.emplace("listen", Value("127.0.0.1:9999"));
    CHECK_HAS(why(o), "touch-to-osc would listen on 127.0.0.1:9999 and send to itself there");
}

TEST_CASE("settings store: what the config file says by now counts when a setting goes back to what it was") {
    StoreTest t;
    auto edited = [&](const std::string& osc, const std::string& a, const std::string& more = "") {
        spill(t.config_path, osc + "[[device]]\nid = \"a\"\nmatch_usb = \"1111:2222\"\n" + a + "[[device]]\nid = \"b\"\nmatch_port = \"3-4\"\n" + more);
        t.s->look_at_config_file(t.files);
        REQUIRE(t.files.wait_idle(5 * kSec));
    };
    auto saved = [&](Overrides o) {
        auto c = t.s->plan(std::move(o), "127.0.0.1");
        REQUIRE_MESSAGE(c.ok(), c.error());
        const std::string text = t.s->text_with(*c);
        t.s->take(std::move(*c), monotonic_ns());
        return text;
    };
    // turned on over OSC, made permanent in the file, turned off over OSC: at the next start it has to be off
    edited("[osc]\nallowed_ips = [\"127.0.0.1\", \"10.0.0.5\"]\n", "rotation = 90\n", "[[device]]\nid = \"c\"\nmatch_port = \"3-5\"\n");
    CHECK_HAS(saved(t.with("a", "rotation", Value(0))), "rotation = 0");
    CHECK(t.s->now().devices[0].rotation == 0);
    Overrides o = t.s->overrides();
    o.allowed_removed = {"10.0.0.5"};
    o.devices_removed = {"c"};
    const std::string text = saved(o);
    CHECK_HAS(text, "allowed_ips_removed = [ \"10.0.0.5\" ]");
    CHECK_HAS(text, "devices_removed = [ \"c\" ]");
    const auto next = parse_settings(t.s->text_now(), "settings", *load_config(t.config_path));
    REQUIRE_MESSAGE(next.ok(), next.error());
    CHECK(next->notes.empty());
    CHECK(apply_overrides(*load_config(t.config_path), next->overrides).devices[0].rotation == 0);
    edited("[osc]\nallowed_ips = [\"127.0.0.1\"]\n", "");
    o = t.s->overrides();
    o.devices["a"].insert_or_assign("rotation", Value(0));
    CHECK(saved(o).empty());
}

TEST_CASE("settings store: a change left to the next run is what the file gets, while this run goes on as it was") {
    StoreTest t;
    Overrides o;
    o.global.emplace("prefix", Value("/other"));
    auto c = t.s->plan(o, "127.0.0.1");
    REQUIRE(c.ok());
    CHECK(c->needs_restart);
    const std::string text = t.s->text_with(*c);
    CHECK_HAS(text, "prefix = \"/other\"");
    t.s->leave_to_next_run(*c);
    CHECK(t.s->now().osc.prefix == "/touch");
    CHECK(t.s->text_now() == text);
}

TEST_CASE("settings store: a refused file is set aside only once this is the one that runs") {
    SavedSettings refused;
    refused.refused = refused.file_exists = true;
    refused.problem = "it was refused";
    StoreTest t(refused);
    spill(t.file.paths.settings, "nonsense");
    CHECK(slurp(t.file.paths.settings) == "nonsense");
    CHECK(t.s->load_problem() == "it was refused");
    t.s->begin(monotonic_ns());
    CHECK(slurp(t.file.paths.settings).empty());
    CHECK(slurp(t.file.paths.settings + ".refused") == "nonsense");
    CHECK_HAS(t.s->load_problem(), "set aside as " + t.file.paths.settings + ".refused");
}
