#include "config/config.h"
#include "config/loose_toml.h"
#include "config/start_config.h"
#include "config/state.h"

#include "support.h"

#include <atomic>
#include <chrono>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

using namespace tto;

namespace {

const char* kBase = R"(
[osc]
listen = "0.0.0.0:9480"
allowed_ips = ["127.0.0.1"]

[[device]]
id = "screen"
usb = "0712:0009"
)";

Result<Config> parse(const std::string& text) { return parse_config(text, "t.toml", "t.toml"); }

std::string refused(const std::string& text) {
    auto c = parse(text);
    return c ? std::string() : c.error();
}

}

TEST_CASE("the minimal config loads with the documented defaults") {
    auto c = parse(kBase);
    REQUIRE(c);
    CHECK(c->osc.prefix == "/touch");
    REQUIRE(c->devices.size() == 1);
    const auto& d = c->devices[0];
    REQUIRE(d.match_usb);
    CHECK(d.match_usb->vendor == 0x0712);
    CHECK(d.match_usb->product == 0x0009);
    CHECK(d.label == "screen");
    CHECK(d.grab);
    CHECK(d.silence_ms == 200);
    CHECK(d.enabled);
    CHECK(d.usb_recovery);
    auto off = parse(std::string(kBase) + "usb_recovery = false\n");
    REQUIRE(off);
    CHECK_FALSE(off->devices[0].usb_recovery);
}

TEST_CASE("config.example.toml is valid") {
    auto c = load_config(std::string(TTO_SOURCE_DIR) + "/config.example.toml");
    INFO((c ? std::string() : c.error()));
    REQUIRE(c);
    CHECK(config_warnings(*c).empty());
}

TEST_CASE("unknown keys, wrong types and out-of-range values are refused naming the key") {
    CHECK(refused(std::string(kBase) + "colour = \"red\"\n").find("device \"screen\" (the 1st [[device]]): colour: unknown key") != std::string::npos);
    CHECK(refused(std::string(kBase) + "rotation = 45\n").find("device \"screen\" (the 1st [[device]]): rotation") != std::string::npos);
    CHECK(refused(std::string(kBase) + "rotation = 300\n").find("device \"screen\" (the 1st [[device]]): rotation: must be 0, 90, 180 or 270") !=
          std::string::npos);
    CHECK(refused(std::string(kBase) + "grab = 1\n").find("device \"screen\" (the 1st [[device]]): grab: must be true or false") != std::string::npos);
    CHECK(refused(std::string(kBase) + "silence_ms = 10\n").find("device \"screen\" (the 1st [[device]]): silence_ms") != std::string::npos);
    CHECK(refused(std::string(kBase) + "mirror = \"z\"\n").find("device \"screen\" (the 1st [[device]]): mirror") != std::string::npos);
    CHECK(refused(std::string(kBase) + "calibration = [1, 2, 3]\n").find("device \"screen\" (the 1st [[device]]): calibration") != std::string::npos);
    CHECK(refused("[osc]\nallowed_ips = [\"127.0.0.1\"]\n[[device]]\nid = \"a\"\nusb = \"712:9\"\n")
              .find("device \"a\" (the 1st [[device]]): usb: must be vendor:product") != std::string::npos);
    CHECK(refused("[osc]\nallowed_ips = [\"127.0.0.1\"]\nlisten = \"nowhere\"\n[[device]]\nid = \"a\"\nusb = \"0001:0002\"\n").find("osc.listen") !=
          std::string::npos);
    CHECK(refused("[osc]\nallowed_ips = [\"localhost\"]\n[[device]]\nid = \"a\"\nusb = \"0001:0002\"\n").find("osc.allowed_ips") != std::string::npos);
    CHECK(refused("[osc]\nallowed_ips = [\"127.0.0.1\"]\nprefix = \"/touch/\"\n[[device]]\nid = \"a\"\nusb = \"0001:0002\"\n").find("osc.prefix") !=
          std::string::npos);
    CHECK(refused("[osc]\nallowed_ips = [\"127.0.0.1\"]\n[[device]]\nid = \"Screen\"\nusb = \"0001:0002\"\n")
              .find("device \"Screen\" (the 1st [[device]]): id: may only use") != std::string::npos);
    for (const auto& [line, why] : std::vector<std::pair<std::string, const char*>>{{"rotation = \"90\"", "rotation: must be a number"},
                                                                                    {"silence_ms = 99.5", "silence_ms: must be a whole number"},
                                                                                    {"aspect = true", "aspect: must be a number"},
                                                                                    {"calibration = 1", "calibration: must be a list of numbers"},
                                                                                    {"calibration = [1, \"0\"]", "calibration: must be a list of numbers"},
                                                                                    {"label = 5", "label: must be a string"}})
        CHECK_HAS(refused(std::string(kBase) + line + "\n"), why);
}

TEST_CASE("a block with single brackets, too many blocks and paths that lead nowhere are refused with what to write") {
    const std::string osc = "[osc]\nallowed_ips = [\"127.0.0.1\"]\n";
    CHECK(refused(osc + "[device]\nid = \"a\"\nmatch_usb = \"0001:0002\"\n") == "t.toml: device: must be a list of tables, each under a line [[device]]");
    CHECK(refused(std::string(kBase) + "[destination]\naddress = \"10.0.0.1:9000\"\n") ==
          "t.toml: destination: must be a list of tables, each under a line [[destination]]");
    std::string many = osc;
    for (int i = 0; i < 17; ++i) many += "[[device]]\nid = \"d" + std::to_string(i) + "\"\nmatch_port = \"1-" + std::to_string(i + 1) + "\"\n";
    CHECK(refused(many) == "t.toml: device: at most 16 allowed");
    CHECK_HAS(refused("[paths]\nsettings = \"settings.toml\"\n" + std::string(kBase)), "paths.settings: must be an absolute path, or \"\"");
    CHECK_HAS(refused("[paths]\nstate = \"~/state.toml\"\n" + std::string(kBase)), "paths.state: must be an absolute path, or \"\"");
    auto odd = parse("[paths]\nsettings = \"/dev/null\"\nstate = \"/dev/zero\"\n" + std::string(kBase));
    REQUIRE(odd);
    const auto warnings = config_warnings(*odd);
    REQUIRE(warnings.size() == 2);
    CHECK_HAS(warnings[0], "paths.settings is /dev/null, which is no file, so changes made over OSC are lost at a restart");
    CHECK_HAS(warnings[1], "paths.state is /dev/zero, which is no file, so nothing is kept between runs");
}

TEST_CASE("an unknown key is answered with the closest known one, and errors name the device") {
    CHECK(refused(std::string(kBase) + "rotaton = 90\n") == "t.toml: device \"screen\" (the 1st [[device]]): rotaton: unknown key (did you mean rotation?)");
    CHECK(refused(std::string(kBase) + "colour = 1\n") == "t.toml: device \"screen\" (the 1st [[device]]): colour: unknown key");
    CHECK(refused(std::string(kBase) + "match_prot = \"3-3\"\n").find("(did you mean match_port?)") != std::string::npos);
    CHECK(refused(std::string(kBase) + "[[destinations]]\naddress = \"10.0.0.1:9000\"\n") == "t.toml: destinations: unknown key (did you mean destination?)");
    CHECK(refused(std::string(kBase) + "[[device]]\nid = \"back\"\nusb = \"0712:0009\"\nrotation = 45\n")
              .find("device \"back\" (the 2nd [[device]]): rotation: must be") != std::string::npos);
    CHECK(refused("[osc]\nallowed_ips = [\"127.0.0.1\"]\n[[device]]\nid = \"device\"\nusb = \"0001:0002\"\n")
              .find("id: \"device\" is a name touch-to-osc uses in its own addresses") != std::string::npos);
}

TEST_CASE("a config that cannot work is refused with what to do") {
    CHECK(refused("[osc]\nallowed_ips = [\"127.0.0.1\"]\n").find("there is no [[device]]") != std::string::npos);
    CHECK(refused("[[device]]\nid = \"a\"\nusb = \"0001:0002\"\n").find("osc.allowed_ips is empty") != std::string::npos);
    CHECK(refused("[osc]\nallowed_ips = [\"127.0.0.1\"]\n[[device]]\nid = \"a\"\n").find("set match_usb (vendor:product) or match_port") != std::string::npos);
    CHECK(refused(std::string(kBase) + "[[device]]\nid = \"screen\"\nport = \"3-3\"\n").find("two devices are called \"screen\"") != std::string::npos);
    CHECK(refused(std::string(kBase) + "[[destination]]\naddress = \"10.0.0.1:9000\"\ntouches = false\nstatus = false\n")
              .find("destination \"10.0.0.1:9000\" (the 1st [[destination]]): sends nothing") != std::string::npos);
    CHECK(refused("x = = 1").find("t.toml:1:") != std::string::npos);
}

TEST_CASE("destinations and mirrors parse") {
    auto c = parse(std::string(kBase) +
                   "mirror = \"xy\"\nrotation = 270\ncalibration = [1, 0, 0, 0, 1, 0]\n[[destination]]\naddress = \"192.168.1.27:9481\"\nstatus = false\n");
    REQUIRE(c);
    CHECK(c->devices[0].mirror == "xy");
    CHECK(c->devices[0].rotation == 270);
    CHECK(c->devices[0].calibration.size() == 6);
    REQUIRE(c->destinations.size() == 1);
    CHECK(c->destinations[0].address.port == 9481);
    CHECK(c->destinations[0].touches);
    CHECK_FALSE(c->destinations[0].status);
}

TEST_CASE("match_usb, match_serial and match_port are the config's names too, and the older ones still work") {
    auto now = parse("[osc]\nallowed_ips = [\"127.0.0.1\"]\n[[device]]\nid = \"a\"\nmatch_usb = \"0712:0009\"\nmatch_serial = \"S1\"\nmatch_port = \"3-3\"\n");
    REQUIRE(now);
    REQUIRE(now->devices[0].match_usb);
    CHECK(now->devices[0].match_usb->product == 0x0009);
    CHECK(now->devices[0].match_serial == "S1");
    CHECK(now->devices[0].match_port == "3-3");
    auto before = parse("[osc]\nallowed_ips = [\"127.0.0.1\"]\n[[device]]\nid = \"a\"\nusb = \"0712:0009\"\nport = \"3-3\"\n");
    REQUIRE(before);
    CHECK(before->devices[0].match_port == "3-3");
    CHECK(refused("[osc]\nallowed_ips = [\"127.0.0.1\"]\n[[device]]\nid = \"a\"\nusb = \"0712:0009\"\nmatch_usb = \"0712:0009\"\n") ==
          "t.toml: device \"a\" (the 1st [[device]]): usb: is the older name of match_usb: give one of them");
}

TEST_CASE("devices that cannot be told apart are named, and ones that can are not") {
    auto two = [](const char* a, const char* b) {
        auto c = parse(std::string("[osc]\nallowed_ips = [\"127.0.0.1\"]\n[[device]]\nid = \"a\"\n") + a + "\n[[device]]\nid = \"b\"\n" + b + "\n");
        REQUIRE(c);
        return config_warnings(*c);
    };
    auto same = two("usb = \"0712:0009\"", "usb = \"0712:0009\"");
    REQUIRE(same.size() == 1);
    CHECK(same[0].find("devices a and b can both read the same touchscreen") == 0);
    CHECK(same[0].find("set match_port") != std::string::npos);
    CHECK(two("usb = \"0712:0009\"\nport = \"3-3\"", "usb = \"0712:0009\"\nport = \"3-4\"").empty());
    CHECK(two("usb = \"0712:0009\"\nport = \"3-3\"", "usb = \"0712:0009\"").empty());
    CHECK(two("usb = \"0712:0009\"", "usb = \"0eef:0001\"").empty());
    auto port = two("port = \"3-3\"", "usb = \"0712:0009\"\nport = \"3-3\"");
    REQUIRE(port.size() == 1);
    CHECK(port[0].find("both name port 3-3") != std::string::npos);
}

TEST_CASE("values that pass as text or as a number but mean nothing are refused") {
    CHECK(refused(std::string(kBase) + "rotation = 1e300\n").find("rotation: must be 0, 90, 180 or 270") != std::string::npos);
    CHECK(refused(std::string(kBase) + "silence_ms = -1e30\n").find("silence_ms: must be 0 (off) or between 50 and 10000") != std::string::npos);
    CHECK(refused("[osc]\nallowed_ips = [\"127.0.0.1\\u0000\"]\n[[device]]\nid = \"a\"\nusb = \"0001:0002\"\n")
              .find("osc.allowed_ips: its 1st entry may only use printable ASCII") != std::string::npos);
    CHECK(refused(std::string(kBase) + "calibration = [0, 0, 0, 0, 0, 0]\n").find("calibration: would put every touch on one line or one spot") !=
          std::string::npos);
    CHECK(refused(std::string(kBase) + "calibration = [1, 2, 0, 2, 4, 0]\n").find("one line or one spot") != std::string::npos);
    CHECK(refused(std::string(kBase) + "calibration = [1, 0, 0, 0, 1, 0]\n").empty());
    CHECK(refused(std::string(kBase) + "calibration = [0, 1, 0, -1, 0, 1]\n").empty());
    std::string odd = refused(std::string(kBase) + "\"col\\u0000our\\u00e9\" = 1\n");
    CHECK(odd.find("unknown key") != std::string::npos);
    for (unsigned char c : odd) CHECK((c >= 0x20 && c < 0x7f));
}

TEST_CASE("the config file is never one of the files touch-to-osc writes, however its path is spelled") {
    TempDir dir;
    mkdir((dir.path + "/sub").c_str(), 0755);
    REQUIRE(symlink(dir.path.c_str(), (dir.path + "/linked").c_str()) == 0);
    const std::string config = dir.path + "/own.toml";
    auto with = [&](const std::string& key, const std::string& path) {
        return parse_config(std::string(kBase) + "[paths]\n" + key + " = \"" + path + "\"\n", config, config);
    };
    for (bool there : {false, true}) {
        if (there) spill(config, "x");
        for (const char* key : {"settings", "state"}) {
            for (const std::string& same :
                 {config, dir.path + "/./own.toml", dir.path + "//own.toml", dir.path + "/sub/../own.toml", dir.path + "/linked/own.toml"}) {
                auto c = with(key, same);
                INFO(same);
                REQUIRE_FALSE(c);
                CHECK_HAS(c.error(), "paths: settings and state must not be the config file itself");
            }
            CHECK(with(key, dir.path + "/other.toml"));
        }
    }
    REQUIRE(symlink(config.c_str(), (dir.path + "/link.toml").c_str()) == 0);
    CHECK_FALSE(with("state", dir.path + "/link.toml"));
    CHECK_HAS(refused(std::string(kBase) + "[paths]\nstate = \"/x/s.toml\"\nsettings = \"/x/./s.toml\"\n"), "two different files");
}

TEST_CASE("what works and is most likely a mistake is warned about") {
    auto warnings = [](const std::string& more) {
        auto c = parse(std::string(kBase) + more);
        REQUIRE(c);
        return config_warnings(*c);
    };
    auto self = warnings("[[destination]]\naddress = \"127.0.0.1:9480\"\n");
    REQUIRE(self.size() == 1);
    CHECK(self[0].find("destination 127.0.0.1:9480 is touch-to-osc's own listen address") == 0);
    CHECK(warnings("[[destination]]\naddress = \"127.0.0.1:9481\"\n").empty());
    CHECK(warnings("[[destination]]\naddress = \"192.0.2.27:9480\"\n").empty());
    auto nobody = warnings("[[destination]]\naddress = \"255.255.255.255:9000\"\n");
    REQUIRE(nobody.size() == 1);
    CHECK_HAS(nobody[0], "names no host");
    for (const char* port : {"/dev/input/event3", "usb3-3"}) {
        auto odd = warnings(std::string("match_port = \"") + port + "\"\n");
        REQUIRE(odd.size() == 1);
        CHECK_HAS(odd[0], "is no USB port, so it matches nothing");
    }
    for (const char* port : {"3-3", "1-1.4", "i2c-ELAN9008:00"}) CHECK(warnings(std::string("match_port = \"") + port + "\"\n").empty());
    auto hosts = parse("[osc]\nallowed_ips = [\"127.0.0.1\", \"0.0.0.0\"]\n[[device]]\nid = \"a\"\nmatch_usb = \"0712:0009\"\n");
    REQUIRE(hosts);
    REQUIRE(config_warnings(*hosts).size() == 1);
    CHECK_HAS(config_warnings(*hosts)[0], "0.0.0.0, which is no host's address");
}

TEST_CASE("errors about a list entry or an address say what is wrong with that one") {
    CHECK_HAS(refused("[osc]\nallowed_ips = [\"127.0.0.1\", \"" + std::string(70, '1') + "\"]\n"),
              "osc.allowed_ips: its 2nd entry is too long (at most 64 characters)");
    CHECK_HAS(refused("[osc]\nallowed_ips = [\"127.0.0.1\", \"\"]\n"), "must be a list of non-empty strings");
    CHECK_HAS(refused("[osc]\nlisten = \"0.0.0.0\"\nallowed_ips = [\"127.0.0.1\"]\n"), "like \"0.0.0.0:9480\"");
    CHECK_HAS(refused("[osc]\nlisten = \"0.0.0.0:0\"\nallowed_ips = [\"127.0.0.1\"]\n"), "osc.listen: must be an IPv4 address");
}

TEST_CASE("a config file that is a folder, missing or too large is refused with the reason") {
    auto dir = load_config("/tmp");
    REQUIRE_FALSE(dir);
    CHECK(dir.error().find("/tmp: ") == 0);
    CHECK(dir.error().find("allowed_ips") == std::string::npos);
    auto none = load_config("/tmp/tto-no-such-config.toml");
    REQUIRE_FALSE(none);
    CHECK_HAS(none.error(), "check the path");
    TempDir temp;
    spill(temp.path + "/big.toml", std::string(kMaxConfigBytes + 1, '#'));
    auto large = load_config(temp.path + "/big.toml");
    REQUIRE_FALSE(large);
    CHECK_HAS(large.error(), "larger than");
    CHECK_HAS(large.error(), "is this the right file");
    CHECK_HAS(load_start_config(temp.path + "/big.toml").refused, "is this the right file");
}

TEST_CASE("a text that does not parse still says what its good lines say") {
    auto said = loose_values(
        "[paths]\nstate = \"/x/state.toml\" # where\n[device.t]\nenabled = false\nlabel = 'a # b'\nrotation = = 90\n[device.\"u-1\"]\n  enabled=false\n"
        "[[destination]]\naddress = \"1.2.3.4:5\"\n");
    CHECK(said["paths.state"] == "/x/state.toml");
    CHECK(said["device.t.enabled"] == "false");
    CHECK(said["device.t.label"] == "a # b");
    CHECK(said["device.u-1.enabled"] == "false");
    CHECK(said.count("device.t.rotation") == 0);
    CHECK(said.count("destination.address") == 0);
    CHECK(loose_values("paths.state = \"/y\"\nx = = 1\n")["paths.state"] == "/y");
    CHECK(loose_values("[paths]\nstate = \"/a\\u0062\"\nx = = 1\n").count("paths.state") == 0);
    CHECK(loose_values("device = { t = { enabled = false } }\n")["device.t.enabled"] == "false");
    CHECK(loose_values("").empty());
    CHECK(loose_values("[\n]\n=\n\"\n'\n[a\nb = 1 2\n").empty());
}

TEST_CASE("a refused config file is replaced by the copy that last worked, wherever its text says the state is kept") {
    TempDir dir;
    const std::string config = dir.path + "/own.toml", state = dir.path + "/kept.toml";
    for (const std::string& paths : {"[paths]\nstate = \"" + state + "\"\n", "paths.state = \"" + state + "\"\n"}) {
        const std::string good = paths + kBase;
        State kept;
        kept.config_path = config;
        kept.config_text = good;
        kept.config_saved = "2026-12-24 10:00:00";
        spill(state, state_text(kept));
        spill(config, good);
        auto fine = load_start_config(config);
        REQUIRE(fine.config);
        CHECK(fine.refused.empty());
        CHECK(fine.text == good);
        for (const std::string& bad : {good + "nonsense = 1\n", good + "x = = 1\n"}) {
            spill(config, bad);
            auto copy = load_start_config(config);
            INFO(bad);
            REQUIRE(copy.config);
            CHECK(copy.text == good);
            CHECK_FALSE(copy.refused.empty());
            CHECK_HAS(copy.problem, "runs on the copy of it that last worked, saved 2026-12-24 10:00:00");
        }
    }
    spill(state, "");
    CHECK_FALSE(load_start_config(config).config);
    for (const char* text : {"[paths]\nstate = \"\"\nnonsense = 1\n", "[paths]\nstate = \"\"\nx = = 1\n"}) {
        spill(config, text);
        const auto start = load_start_config(config);
        CHECK_FALSE(start.config);
        CHECK(start.problem.empty());
        CHECK(state_path_in(text).empty());
    }
    for (const char* text : {"", "x = = 1\n", "[paths]\nstate = \"kept.toml\"\nx = = 1\n"}) CHECK(state_path_in(text) == Config().paths.state);
}

TEST_CASE("the config file is read again only when it changed") {
    TempDir dir;
    Worker worker("files");
    ConfigFile f(dir.path + "/own.toml");
    auto looked = [&] {
        f.look(worker);
        REQUIRE(worker.wait_idle(5 * kSec));
        return f.last();
    };
    CHECK(f.last() == nullptr);
    CHECK(looked() == nullptr);
    spill(f.path(), kBase);
    const auto first = looked();
    REQUIRE(first);
    CHECK(first->devices[0].rotation == 0);
    CHECK(looked() == first);
    spill(f.path(), std::string(kBase) + "rotation = 90\n");
    REQUIRE(looked());
    CHECK(f.last()->devices[0].rotation == 90);
    spill(f.path(), "x = = 1");
    CHECK(looked() == nullptr);
    spill(f.path(), kBase);
    REQUIRE(looked());
    unlink(f.path().c_str());
    CHECK(looked() == nullptr);

    spill(f.path(), kBase);
    REQUIRE(looked());
    std::atomic<bool> go{false};
    worker.add([&] {
        while (!go) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    });
    spill(f.path(), std::string(kBase) + "rotation = 180\n");
    for (int i = 0; i < 50; ++i) f.look(worker);
    CHECK(f.last()->devices[0].rotation == 0);
    go = true;
    REQUIRE(worker.wait_idle(5 * kSec));
    CHECK(f.last()->devices[0].rotation == 180);
}
