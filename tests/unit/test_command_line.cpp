#include "tools/command_line.h"

#include "support.h"

using namespace tto;

namespace {

CommandLine good(const std::vector<std::string>& args) {
    auto l = read_command_line(args);
    REQUIRE_MESSAGE(l.ok(), l.error());
    return *l;
}

std::string refused(const std::vector<std::string>& args) {
    auto l = read_command_line(args);
    return l ? "it was taken" : l.error();
}

using Mode = CommandLine::Mode;

}

TEST_CASE("command line: each mode, with its values given either way") {
    CHECK(good({}).mode == Mode::run);
    CHECK(good({}).config == "/etc/touch-to-osc/touch-to-osc.toml");
    CHECK_FALSE(good({}).config_given);
    CHECK(good({"--config=/x"}).config == "/x");
    CHECK(good({"--config", "/x"}).config == "/x");
    CHECK(good({"--config", "/x"}).config_given);
    CHECK(good({"--check-config"}).mode == Mode::check_config);
    CHECK(good({"--check-config=/x"}).config == "/x");
    CHECK(good({"--check-config", "/x"}).config == "/x");
    CHECK(good({"--config=/x", "--check-config"}).config == "/x");
    CHECK(good({"--list"}).mode == Mode::list);
    CHECK(good({"--list", "--all"}).all);
    CHECK(good({"--list", "--touch"}).touch_seconds == 30);
    CHECK(good({"--list", "--touch", "8"}).touch_seconds == 8);
    CHECK(good({"--touch=8", "--list"}).touch_seconds == 8);
    CHECK(good({"--dump"}).device.empty());
    CHECK(good({"--dump=t"}).device == "t");
    CHECK(good({"--dump", "t", "--config=/x"}).device == "t");
    CHECK(good({"--status"}).mode == Mode::status);
    CHECK(good({"--version"}).mode == Mode::version);
    CHECK(good({"-h"}).mode == Mode::help);
}

TEST_CASE("command line: everything after --send is the command") {
    const CommandLine l = good({"--config=/x", "--send", "device/t/calibration", "1", "-0.02", "--list"});
    CHECK(l.mode == Mode::send);
    CHECK(l.words == std::vector<std::string>{"device/t/calibration", "1", "-0.02", "--list"});
    CHECK(good({"--send=ping", "5"}).words == std::vector<std::string>{"ping", "5"});
    CHECK(good({"--send"}).words.empty());
}

TEST_CASE("command line: what is not certain is refused, never a daemon by mistake") {
    CHECK(refused({"--config"}) == "--config needs a value: --config=FILE");
    CHECK(refused({"--config="}) == "--config needs a value: --config=FILE");
    CHECK(refused({"--config", "--status"}) == "--config needs a value: --config=FILE");
    CHECK(refused({"--version=9"}) == "--version takes no value");
    CHECK(refused({"--check-config", "--status"}) == "--check-config and --status do not go together");
    CHECK(refused({"--list", "--status"}) == "--list and --status do not go together");
    CHECK(refused({"--config=/a", "--config=/b"}) == "--config is given twice");
    CHECK(refused({"--config=/a", "--check-config=/b"}) == "two config files are given: /a and /b");
    CHECK(refused({"--touch=5"}) == "--touch goes with --list");
    CHECK(refused({"--all"}) == "--all goes with --list");
    CHECK(refused({"--list", "--all", "--touch"}) == "--all and --touch do not go together");
    CHECK_HAS(refused({"--list", "--touch=0"}), "--touch takes the seconds to wait, 1-600");
    CHECK_HAS(refused({"--list", "--touch=5s"}), "--touch takes the seconds to wait, 1-600");
    CHECK(refused({"status"}) == "unexpected argument \"status\"");
    CHECK(refused({"--stats"}) == "unknown option --stats (did you mean --status?)");
    CHECK(refused({"--frobnicate"}) == "unknown option --frobnicate");
}
