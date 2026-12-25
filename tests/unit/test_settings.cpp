#include "config/settings_file.h"
#include "core/text.h"

#include "support.h"

#include <sys/stat.h>
#include <unistd.h>

using namespace tto;

namespace {

Config config(const std::string& osc, const std::string& device = "", const std::string& more = "") {
    auto c = parse_config("[osc]\n" + osc + "\n[[device]]\nid = \"screen\"\nmatch_usb = \"0712:0009\"\n" + device + "\n" + more, "t.toml", "t.toml");
    INFO((c ? std::string() : c.error()));
    REQUIRE(c);
    return *c;
}

Config base(const std::string& extra_host = "", int rotation = 0) {
    return config("allowed_ips = [\"127.0.0.1\", \"192.168.1.27\"" + extra_host + "]", "rotation = " + std::to_string(rotation));
}

SavedSettings parsed(const std::string& text, const Config& file, bool file_wins = true) {
    auto r = parse_settings(text, "s.toml", file, file_wins);
    INFO((r ? std::string() : r.error()));
    REQUIRE(r);
    return std::move(*r);
}

std::string refusal(const std::string& text) {
    auto r = parse_settings(text, "s.toml", base());
    return r ? std::string("(taken)") : r.error();
}

std::string only_note(const SavedSettings& s) {
    REQUIRE(s.notes.size() == 1);
    return s.notes[0];
}

DeviceConfig device(const std::string& id, const std::string& usb, const std::string& port = "") {
    DeviceConfig d;
    d.id = d.label = id;
    d.match_usb = parse_usb_id(usb);
    d.match_port = port;
    return d;
}

DestinationConfig destination(const std::string& address, bool touches = true, bool status = true) {
    DestinationConfig d;
    d.address = *parse_address(address);
    d.touches = touches;
    d.status = status;
    return d;
}

using Names = std::vector<std::string>;

}

TEST_CASE("every kind of saved setting survives the settings file and comes back the same") {
    Config b = base();
    Overrides o;
    o.global = {{"log_level", Value("debug")}, {"listen", Value("0.0.0.0:9490")}, {"prefix", Value("/panel")}};
    o.allowed_added = {"10.0.0.5"};
    o.allowed_removed = {"192.168.1.27"};
    o.destinations_added = {destination("192.168.1.27:9481", true, false)};
    o.destinations_added[0].plain = true;
    o.devices_added = {device("back", "0712:0009", "3-4")};
    o.devices["back"] = {{"rotation", Value(90)}};
    Values& x = o.devices["screen"];
    x = {{"label", Value("the screen")},
         {"enabled", Value(false)},
         {"rotation", Value(90)},
         {"mirror", Value("x")},
         {"calibration", Value(Numbers{1, 0, 0.01, 0, 1, -0.02})},
         {"aspect", Value(1.25)},
         {"silence_ms", Value(300)},
         {"grab", Value(false)},
         {"match_usb", Value("1234:abcd")},
         {"match_serial", Value("SN1")},
         {"match_port", Value("3-3")},
         {"usb_recovery", Value(false)}};
    REQUIRE(x.size() == device_settings().size());
    FileValues said;
    note_file_values(Overrides(), o, b, said);
    CHECK(said.devices.count("back") == 0);
    std::string text = settings_text(o, said, "/etc/touch-to-osc/touch-to-osc.toml");
    INFO(text);
    auto back = parsed(text, b);
    CHECK(back.notes.empty());
    CHECK_FALSE(back.rewrite);
    CHECK(back.overrides == o);
    CHECK(back.file_said == said);
    CHECK(settings_text(back.overrides, back.file_said, "/etc/touch-to-osc/touch-to-osc.toml") == text);
    Config now = apply_overrides(b, back.overrides);
    REQUIRE(now.devices.size() == 2);
    const DeviceConfig& d = now.devices[0];
    CHECK(d.label == "the screen");
    CHECK_FALSE(d.enabled);
    CHECK(d.rotation == 90);
    CHECK(d.mirror == "x");
    CHECK(d.calibration == Numbers{1, 0, 0.01, 0, 1, -0.02});
    CHECK(d.aspect == 1.25);
    CHECK(d.silence_ms == 300);
    CHECK_FALSE(d.grab);
    CHECK(d.match_text() == "usb 1234:abcd, serial SN1, port 3-3");
    CHECK_FALSE(d.usb_recovery);
    CHECK(now.devices[1].id == "back");
    CHECK(now.devices[1].rotation == 90);
    CHECK(now.log.level == "debug");
    CHECK(now.osc.listen.text() == "0.0.0.0:9490");
    CHECK(now.osc.prefix == "/panel");
    CHECK(now.osc.allowed_ips == Names{"127.0.0.1", "10.0.0.5"});
    REQUIRE(now.destinations.size() == 1);
    CHECK(now.destinations[0].text() == "192.168.1.27:9481 touches plain");
}

TEST_CASE("a setting equal to the config's value is not an override") {
    Config b = base();
    Overrides o;
    o.devices["screen"] = {{"rotation", Value(0)}, {"match_usb", Value("0712:0009")}, {"label", Value("screen")}};
    o.global = {{"log_level", Value("info")}};
    o.allowed_added = b.osc.allowed_ips;
    o.allowed_removed = {"10.9.9.9"};
    o.devices_removed = {"nobody"};
    o.destinations_removed = {"10.0.0.7:9000"};
    CHECK(without_idle(o, {&b}).empty());
    o.devices["screen"].insert_or_assign("rotation", Value(180));
    CHECK(override_names(without_idle(o, {&b})) == Names{"device/screen/rotation"});
    o = Overrides();
    o.devices_added = {device("back", "0712:0009", "3-4")};
    o.devices["back"] = {{"match_port", Value("3-4")}, {"silence_ms", Value(200)}, {"grab", Value(false)}};
    CHECK(override_names(without_idle(o, {&b})) == Names{"devices", "device/back/grab"});
}

TEST_CASE("settings of a device go with it, and one added under its id starts clean") {
    Config b = config("allowed_ips = [\"127.0.0.1\"]", "", "[[device]]\nid = \"side\"\nmatch_usb = \"0eef:0001\"\nmatch_serial = \"S1\"\n");
    Overrides o;
    o.devices_added = {device("back", "0712:0009", "3-4")};
    o.devices["back"] = {{"rotation", Value(90)}, {"enabled", Value(false)}};
    o.devices["side"] = {{"rotation", Value(180)}};
    Overrides gone = o;
    gone.devices_added.clear();
    CHECK(override_names(without_idle(gone, {&b})) == Names{"device/side/rotation"});
    gone = o;
    gone.devices_removed = {"side"};
    CHECK(override_names(without_idle(gone, {&b})) == Names{"devices", "device/back/enabled", "device/back/rotation"});
    CHECK(forget_override(o, "devices"));
    CHECK(override_names(without_idle(o, {&b})) == Names{"device/side/rotation"});
}

TEST_CASE("forgetting one setting, a whole list, a whole device or a missing one") {
    Overrides o;
    o.devices["screen"] = {{"rotation", Value(90)}, {"label", Value("x")}};
    o.unused_devices["gone"] = {{"rotation", Value(180)}};
    o.global = {{"log_level", Value("debug")}, {"listen", Value("0.0.0.0:1")}};
    o.allowed_added = {"10.0.0.5"};
    o.devices_removed = {"side"};
    o.destinations_removed = {"10.0.0.7:9000"};
    CHECK(forget_override(o, "device/screen/rotation"));
    for (const char* missing : {"device/screen/rotation", "device/nope/label", "device/nope", "colour", "", "device", "device/screen/label/x", "prefix"}) {
        INFO(missing);
        CHECK_FALSE(forget_override(o, missing));
    }
    CHECK(override_names(o) == Names{"log_level", "listen", "devices", "allowed_ips", "saved_destinations", "device/screen/label"});
    for (const char* name : {"allowed_ips", "device/gone", "device/screen", "log_level", "listen", "devices", "saved_destinations"}) {
        INFO(name);
        CHECK(forget_override(o, name));
    }
    CHECK(o.empty());
}

TEST_CASE("a settings file with a bad value is refused naming the key, in the config's words") {
    CHECK_HAS(refusal("[device.screen]\nrotation = 45\n"), "s.toml: device.screen.rotation: must be 0, 90, 180 or 270");
    CHECK_HAS(refusal("colour = 1\n"), "colour: unknown key");
    CHECK_HAS(refusal("allowed_ips = [\"127.0.0.1\"]\n"), "allowed_ips: unknown key (did you mean allowed_ips_added?)");
    CHECK_HAS(refusal("[device.screen]\nmatch_usb = \"nope\"\n"), "device.screen.match_usb: must be vendor:product");
    CHECK_HAS(refusal("x = = 1"), "s.toml:1:");
    CHECK_HAS(refusal("[[devices_added]]\nmatch_usb = \"0712:0009\"\n"), "devices_added[1].id: is missing");
    CHECK_HAS(refusal("[[devices_added]]\nid = \"b\"\n"), "devices_added[1]: matches nothing");
    CHECK_HAS(refusal("[[devices_added]]\nid = \"b\"\nmatch_port = \"3-3\"\n[[devices_added]]\nid = \"b\"\nmatch_port = \"3-4\"\n"), "\"b\" is listed twice");
    CHECK_HAS(refusal("[[devices_added]]\nid = \"device\"\nmatch_usb = \"0712:0009\"\n"), "is a name touch-to-osc uses");
    CHECK_HAS(refusal("allowed_ips_added = [\"10.0.0.5\\u0000\"]\n"), "allowed_ips_added: its 1st entry may only use printable ASCII");
    CHECK_HAS(refusal("allowed_ips_removed = [\"localhost\"]\n"), "allowed_ips_removed: 'localhost' is not an IPv4 address");
    CHECK_HAS(refusal("[device.screen]\nsilence_ms = 1e300\n"), "device.screen.silence_ms: must be 0 (off) or between 50 and 10000");
    CHECK_HAS(refusal("[device.screen]\ncalibration = [1, 2, 3]\n"), "device.screen.calibration: must be six numbers");
    CHECK_HAS(refusal("prefix = \"touch\"\n"), "prefix: must look like");
    CHECK_HAS(refusal("listen = \"nowhere\"\n"), "listen: must be an IPv4 address");
    CHECK_HAS(refusal("[[saved_destinations_added]]\naddress = \"10.0.0.7:9000\"\ntouches = false\nstatus = false\n"),
              "saved_destinations_added[1]: sends nothing");
    CHECK_HAS(refusal("saved_destinations_removed = [\"x\"]\n"), "saved_destinations_removed: must be an IPv4 address and a port");
}

TEST_CASE("a saved setting the config file has since made impossible is dropped by itself, and the rest stays") {
    Config b = base();
    auto rotation = [&](const SavedSettings& s) { return apply_overrides(b, s.overrides).devices[0].rotation; };

    auto hosts = parsed("allowed_ips_removed = [\"127.0.0.1\", \"192.168.1.27\"]\n[device.screen]\nrotation = 90\n", b);
    CHECK(hosts.rewrite);
    CHECK_HAS(only_note(hosts), "would lock out every host: they are allowed again");
    CHECK(apply_overrides(b, hosts.overrides).osc.allowed_ips == b.osc.allowed_ips);
    CHECK(rotation(hosts) == 90);

    auto match = parsed("[device.screen]\nmatch_usb = \"\"\nrotation = 90\n", b);
    CHECK(match.rewrite);
    CHECK(only_note(match).find("device/screen: its match_usb and match_port saved over OSC would leave it matching nothing") == 0);
    CHECK(apply_overrides(b, match.overrides).devices[0].match_usb);
    CHECK(rotation(match) == 90);

    auto flat = parsed("[device.screen]\ncalibration = [0, 0, 0.5, 0, 0, 0.5]\nrotation = 90\n", b);
    CHECK(flat.rewrite);
    CHECK(only_note(flat) == "device/screen/calibration: the calibration saved over OSC would put every touch on one line, so it is dropped");
    CHECK(apply_overrides(b, flat.overrides).devices[0].calibration.empty());
    CHECK(rotation(flat) == 90);

    auto devices = parsed("devices_removed = [\"screen\"]\nlog_level = \"debug\"\n", b);
    CHECK(devices.rewrite);
    CHECK_HAS(only_note(devices), "would leave no device: they are read again");
    CHECK(apply_overrides(b, devices.overrides).devices.size() == 1);
    CHECK(apply_overrides(b, devices.overrides).log.level == "debug");
}

TEST_CASE("settings for a device no longer in the config are kept but not used") {
    Config b = base();
    auto r = parsed("[device.gone]\nrotation = 90\n[device.screen]\nrotation = 180\n", b);
    CHECK_HAS(only_note(r), "\"gone\" are kept but not used");
    CHECK(override_names(r.overrides) == Names{"device/screen/rotation"});
    CHECK_HAS(settings_text(r.overrides, r.file_said, "c.toml"), "[device.gone]");
    auto again = parsed(settings_text(r.overrides, r.file_said, "c.toml"), b);
    CHECK_FALSE(again.rewrite);
    CHECK(again.overrides == r.overrides);
}

TEST_CASE("a host added to the config file is never hidden by allowed hosts changed over OSC") {
    Overrides o;
    o.allowed_added = {"10.0.0.5"};
    CHECK(apply_overrides(base(", \"192.168.1.90\""), o).osc.allowed_ips == Names{"127.0.0.1", "192.168.1.27", "192.168.1.90", "10.0.0.5"});
}

TEST_CASE("a config value changed after a setting was saved over OSC applies at the next start") {
    const char* saved = "[device.screen]\nrotation = 90\n[config_values.device.screen]\nrotation = 0\n";
    auto same = parsed(saved, base("", 0));
    CHECK(same.notes.empty());
    CHECK_FALSE(same.rewrite);
    CHECK(apply_overrides(base("", 0), same.overrides).devices[0].rotation == 90);
    auto edited = parsed(saved, base("", 180));
    CHECK(edited.rewrite);
    CHECK(only_note(edited) ==
          "device/screen/rotation: the config file changed from 0 to 180 after 90 was saved over OSC, so the config file's 180 applies now");
    CHECK(edited.overrides.empty());
    CHECK(edited.file_said.empty());
    // a file saved by a version that did not keep what the config said: kept as it is, and the rule holds from now on
    auto older = parsed("[device.screen]\nrotation = 90\n", base("", 180));
    CHECK(older.notes.empty());
    CHECK(older.rewrite);
    CHECK(apply_overrides(base("", 180), older.overrides).devices[0].rotation == 90);
    CHECK(older.file_said.devices.at("screen").at("rotation") == Value(180));
}

TEST_CASE("the listen address and the prefix follow the same rule: a config value changed afterwards applies") {
    auto with = [](const std::string& listen, const std::string& prefix) {
        return config("listen = \"" + listen + "\"\nprefix = \"" + prefix + "\"\nallowed_ips = [\"127.0.0.1\"]");
    };
    Config file = with("0.0.0.0:9480", "/touch");
    Overrides over;
    over.global = {{"listen", Value("0.0.0.0:9500")}, {"prefix", Value("/panel")}};
    FileValues said;
    note_file_values(Overrides(), over, file, said);
    CHECK(said.global.at("listen") == Value("0.0.0.0:9480"));
    CHECK(said.global.at("prefix") == Value("/touch"));
    const std::string saved = settings_text(over, said, "t.toml");
    CHECK_HAS(saved, "[config_values]");

    auto same = parsed(saved, file);
    CHECK(same.notes.empty());
    CHECK_FALSE(same.rewrite);
    CHECK(apply_overrides(file, same.overrides).osc.listen.port == 9500);
    CHECK(apply_overrides(file, same.overrides).osc.prefix == "/panel");

    Config moved = with("0.0.0.0:9600", "/touch");
    auto listen = parsed(saved, moved);
    CHECK(listen.rewrite);
    CHECK(only_note(listen) == "listen: the config file changed from \"0.0.0.0:9480\" to \"0.0.0.0:9600\" after \"0.0.0.0:9500\" was saved over OSC, so the "
                               "config file's \"0.0.0.0:9600\" applies now");
    CHECK(apply_overrides(moved, listen.overrides).osc.listen.port == 9600);
    CHECK(apply_overrides(moved, listen.overrides).osc.prefix == "/panel");

    Config renamed = with("0.0.0.0:9480", "/wall");
    auto prefix = parsed(saved, renamed);
    CHECK(only_note(prefix).find("prefix: the config file changed from \"/touch\" to \"/wall\"") == 0);
    CHECK(apply_overrides(renamed, prefix.overrides).osc.prefix == "/wall");
    CHECK(apply_overrides(renamed, prefix.overrides).osc.listen.port == 9500);

    auto copy = parsed(saved, moved, false);
    CHECK(copy.notes.empty());
    CHECK_FALSE(copy.rewrite);
    CHECK(apply_overrides(moved, copy.overrides).osc.listen.port == 9500);
    auto older_copy = parsed("listen = \"0.0.0.0:9500\"\n", moved, false);
    CHECK_FALSE(older_copy.rewrite);
    CHECK(older_copy.file_said.empty());

    Overrides gone = over;
    gone.global.erase("listen");
    note_file_values(over, gone, file, said);
    CHECK(said.global.count("listen") == 0);
    CHECK(said.global.count("prefix") == 1);
}

TEST_CASE("what the config file said is recorded when a setting changes, and only then") {
    Config file = base("", 0), edited = base("", 180);
    FileValues said;
    auto rotation = [&] { return said.devices.at("screen").at("rotation"); };
    Overrides before, after;
    after.devices["screen"] = {{"rotation", Value(90)}};
    note_file_values(before, after, file, said);
    CHECK(rotation() == Value(0));
    Overrides later = after;
    later.devices["screen"].emplace("label", Value("x"));
    note_file_values(after, later, edited, said);
    CHECK(rotation() == Value(0));
    CHECK(said.devices.at("screen").at("label") == Value("screen"));
    Overrides changed = later;
    changed.devices["screen"].insert_or_assign("rotation", Value(270));
    note_file_values(later, changed, edited, said);
    CHECK(rotation() == Value(180));
    CHECK_HAS(settings_text(changed, said, "c.toml"), "[config_values.device.screen]");
    Overrides forgot = changed;
    forgot.devices["screen"].erase("rotation");
    note_file_values(changed, forgot, edited, said);
    CHECK(said.devices.at("screen").count("rotation") == 0);
    note_file_values(forgot, Overrides(), edited, said);
    CHECK(said.empty());
}

TEST_CASE("a saved listen address or destination that would have touch-to-osc send to itself is dropped") {
    Config c = config("allowed_ips = [\"127.0.0.1\"]", "", "[[destination]]\naddress = \"127.0.0.1:9500\"\n");
    auto listen = parsed("listen = \"0.0.0.0:9500\"\nlog_level = \"debug\"\n", c);
    CHECK(override_names(listen.overrides) == Names{"log_level"});
    CHECK_HAS(only_note(listen), "is the address of a destination now");
    auto dest = parsed("[[saved_destinations_added]]\naddress = \"127.0.0.1:9480\"\ntouches = true\nstatus = true\n", c);
    CHECK(dest.overrides.destinations_added.empty());
    CHECK_HAS(only_note(dest), "touch-to-osc's own listen address now: it is dropped");
}

TEST_CASE("an address is this machine's own by its interfaces, not only by its spelling") {
    CHECK(sends_to_itself({"0.0.0.0", 9480}, {"127.0.0.1", 9480}));
    CHECK(sends_to_itself({"0.0.0.0", 9480}, {"127.9.9.9", 9480}));
    CHECK(sends_to_itself({"192.0.2.50", 9480}, {"192.0.2.50", 9480}));
    CHECK_FALSE(sends_to_itself({"192.0.2.50", 9480}, {"127.0.0.1", 9480}));
    CHECK_FALSE(sends_to_itself({"0.0.0.0", 9480}, {"127.0.0.1", 9481}));
    CHECK_FALSE(sends_to_itself({"0.0.0.0", 9480}, {"192.0.2.27", 9480}));
    CHECK(has(own_ips(), "127.0.0.1"));
    for (const std::string& ip : own_ips()) CHECK_MESSAGE(sends_to_itself({"0.0.0.0", 9480}, {ip, 9480}), ip);
}

TEST_CASE("a destination saved over OSC that the config file has by now is the config file's") {
    Config c = config("allowed_ips = [\"127.0.0.1\"]", "", "[[destination]]\naddress = \"10.0.0.7:9000\"\nstatus = false\n");
    const std::string saved = "[[saved_destinations_added]]\naddress = \"10.0.0.7:9000\"\ntouches = true\nstatus = ";
    auto other = parsed(saved + "true\n", c);
    CHECK(other.overrides.empty());
    CHECK(other.rewrite);
    CHECK(only_note(other) ==
          "destination 10.0.0.7:9000 touches status was saved over OSC and the config file has 10.0.0.7:9000 touches now: the config file's applies");
    auto same = parsed(saved + "false\n", c);
    CHECK(same.overrides.empty());
    CHECK(same.notes.empty());
    auto instead = parsed("saved_destinations_removed = [\"10.0.0.7:9000\"]\n" + saved + "true\n", c);
    CHECK(instead.notes.empty());
    CHECK_FALSE(instead.rewrite);
    Config now = apply_overrides(c, instead.overrides);
    REQUIRE(now.destinations.size() == 1);
    CHECK(now.destinations[0].status);
}

TEST_CASE("what was added over OSC and does not fit any more is kept, and a note says it is not used") {
    std::string many;
    for (int i = 0; i < int(kMaxDestinations); ++i) many += "[[destination]]\naddress = \"10.0.1." + std::to_string(i + 1) + ":9000\"\n";
    for (int i = 1; i < int(kMaxDevices); ++i) many += "[[device]]\nid = \"d" + std::to_string(i) + "\"\nmatch_port = \"4-" + std::to_string(i) + "\"\n";
    std::string hosts = "allowed_ips = [\"127.0.0.1\"";
    for (int i = 1; i < int(kMaxAllowedIps); ++i) hosts += ", \"10.0.2." + std::to_string(i) + "\"";
    Config full = config(hosts + "]", "", many);
    auto r = parsed("allowed_ips_added = [\"10.0.0.5\"]\n[[saved_destinations_added]]\naddress = \"10.0.0.7:9000\"\n"
                    "[[devices_added]]\nid = \"extra\"\nmatch_usb = \"0712:0009\"\nmatch_port = \"3-4\"\n",
                    full);
    REQUIRE(r.notes.size() == 3);
    CHECK_HAS(r.notes[0], "device \"extra\" was saved over OSC and is not used: with the config file as it is now there would be more than 16 devices");
    CHECK_HAS(r.notes[1], "destination 10.0.0.7:9000 was saved over OSC and is not used");
    CHECK_HAS(r.notes[2], "allowed host 10.0.0.5 was saved over OSC and is not used");
    CHECK(override_names(r.overrides) == Names{"devices", "allowed_ips", "saved_destinations"});
    Config now = apply_overrides(full, r.overrides);
    CHECK(now.devices.size() == kMaxDevices);
    CHECK(now.destinations.size() == kMaxDestinations);
    CHECK(now.osc.allowed_ips.size() == kMaxAllowedIps);
}

TEST_CASE("a value is kept in one form, however it was written") {
    Config b = base();
    CHECK(parsed("[device.screen]\nmatch_usb = \"0712:0009\"\nlabel = \"\"\n", b).overrides.empty());
    auto r = parsed("[device.screen]\nmatch_usb = \"0EEF:00AB\"\nrotation = 90.0\n", b);
    CHECK(r.overrides.devices.at("screen").at("match_usb") == Value("0eef:00ab"));
    CHECK(r.overrides.devices.at("screen").at("rotation") == Value(90));
}

TEST_CASE("a device added over OSC that the config file now has by the same id is the config file's") {
    Config b = base();
    Overrides o;
    o.devices_added = {device("screen", "", "3-9")};
    auto back = parsed(settings_text(o, FileValues(), "t.toml"), b);
    CHECK(back.overrides.devices_added.empty());
    CHECK(back.rewrite);
    CHECK_HAS(only_note(back), "the config file's applies");
    o.devices["screen"].emplace("enabled", Value(false));
    back = parsed(settings_text(o, FileValues(), "t.toml"), b);
    CHECK(back.overrides.empty());
    CHECK_HAS(only_note(back), "the config file's applies, and what was changed for it over OSC is dropped");
    o = Overrides();
    o.devices_added = {device("back", "0712:0009")};
    o.devices_removed = {"screen"};
    auto swapped = parsed(settings_text(o, FileValues(), "t.toml"), b);
    CHECK_FALSE(swapped.rewrite);
    Config only = apply_overrides(b, swapped.overrides);
    REQUIRE(only.devices.size() == 1);
    CHECK(only.devices[0].id == "back");
}

TEST_CASE("only listen, prefix and the list of devices need a new start") {
    Overrides a, b;
    b.global.emplace("log_level", Value("debug"));
    b.devices["screen"].emplace("grab", Value(false));
    b.allowed_added = {"10.0.0.5"};
    b.destinations_removed = {"10.0.0.7:9000"};
    CHECK_FALSE(needs_restart(a, b));
    for (const char* name : {"listen", "prefix"}) {
        Overrides c = b;
        c.global.emplace(name, Value(name));
        CHECK(needs_restart(b, c));
        CHECK_FALSE(needs_restart(c, c));
    }
    Overrides added = b, removed = b;
    added.devices_added = {device("back", "0712:0009")};
    removed.devices_removed = {"screen"};
    CHECK(needs_restart(b, added));
    CHECK(needs_restart(b, removed));
    CHECK(needs_restart(added, removed));
}

TEST_CASE("loading never touches the file, and a refused one keeps the screens it turned off") {
    TempDir dir;
    Config c = base();
    c.paths.settings = dir.path + "/settings.toml";
    CHECK_FALSE(load_settings(c).file_exists);
    for (const char* text : {"[device.screen]\nenabled = false\nrotation = 45\n", "[device.screen]\nenabled = false\nx = = 1\n"}) {
        spill(c.paths.settings, text);
        SavedSettings s = load_settings(c);
        INFO(s.problem);
        CHECK(s.refused);
        CHECK(slurp(c.paths.settings) == text);
        CHECK_HAS(s.problem, "the settings file was refused: ");
        CHECK_HAS(s.problem, "; device screen stays turned off as it was saved");
        CHECK_FALSE(apply_overrides(c, s.overrides).devices[0].enabled);
        set_aside(c.paths.settings, s);
        CHECK_FALSE(s.file_exists);
        CHECK_HAS(s.problem, "it was set aside as " + c.paths.settings + ".refused");
        CHECK(slurp(c.paths.settings + ".refused") == text);
        CHECK(access(c.paths.settings.c_str(), F_OK) != 0);
    }
    REQUIRE(mkdir(c.paths.settings.c_str(), 0755) == 0);
    SavedSettings s = load_settings(c);
    CHECK(s.refused);
    CHECK_HAS(s.problem, "the settings file cannot be read: ");
    // something in the way of the name it would get
    REQUIRE(rmdir(c.paths.settings.c_str()) == 0);
    REQUIRE(unlink((c.paths.settings + ".refused").c_str()) == 0);
    REQUIRE(mkdir((c.paths.settings + ".refused").c_str(), 0755) == 0);
    spill(c.paths.settings, "x = = 1\n");
    s = load_settings(c);
    set_aside(c.paths.settings, s);
    CHECK(s.file_exists);
    CHECK_HAS(s.problem, "; setting it aside failed (");
    CHECK_HAS(s.problem, ") and touch-to-osc runs on the config file");
}

TEST_CASE("every row of the settings tables is complete") {
    DeviceConfig d;
    d.id = d.label = "x";
    for (const auto& s : device_settings()) {
        INFO(s.name);
        CHECK(std::string(s.help).size() > 10);
        const Value v = s.get(d);
        CHECK((!s.problem || s.problem(v).empty()));
        CHECK(normal(s, d, v) == v);
        CHECK((s.kind == Kind::text) == (s.max_length > 0));
        CHECK(find_setting(device_settings(), s.name) == &s);
    }
    Config c;
    for (const auto& s : global_settings()) {
        INFO(s.name);
        CHECK(s.problem(s.get(c)).empty());
        CHECK(normal(s, c, s.get(c)) == s.get(c));
    }
    CHECK(shown(Value("a")) == "\"a\"");
    CHECK(shown(Value(true)) == "true");
    CHECK(shown(Value(90)) == "90");
    CHECK(shown(Value(1.25)) == "1.25");
    CHECK(shown(Value(Numbers{1, 0.5})) == "[1, 0.5]");
}
