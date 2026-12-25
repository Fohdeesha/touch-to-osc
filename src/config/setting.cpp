#include "config/setting.h"

#include "core/log.h"
#include "core/text.h"
#include "osc/osc.h"

#include <algorithm>
#include <cmath>
#include <type_traits>

namespace tto {

namespace {

template <typename T, typename Field>
std::function<Value(const T&)> get(Field T::* field) {
    return [field](const T& o) { return Value(o.*field); };
}

template <typename T, typename Field>
std::function<void(T&, const Value&)> set(Field T::* field) {
    return [field](T& o, const Value& v) {
        if constexpr (std::is_same_v<Field, bool>) o.*field = v.flag();
        else if constexpr (std::is_same_v<Field, int>) o.*field = int(v.whole());
        else if constexpr (std::is_same_v<Field, double>) o.*field = v.number();
        else if constexpr (std::is_same_v<Field, std::string>) o.*field = v.text();
        else o.*field = v.numbers();
    };
}

std::string rotation_problem(const Value& v) {
    int64_t r = v.whole();
    return r == 0 || r == 90 || r == 180 || r == 270 ? "" : "must be 0, 90, 180 or 270";
}

std::string mirror_problem(const Value& v) {
    const std::string& m = v.text();
    return m.empty() || m == "x" || m == "y" || m == "xy" ? "" : "must be \"\", \"x\", \"y\" or \"xy\"";
}

std::string calibration_problem(const Value& v) {
    const Numbers& c = v.numbers();
    if (c.empty()) return {};
    bool good = c.size() == 6;
    for (double x : c) good = good && std::isfinite(x) && std::abs(x) <= 100.0;
    if (!good) return "must be six numbers [a, b, c, d, e, f] as in config.example.toml, each between -100 and 100, or none";
    return is_flat_calibration(c) ? "would put every touch on one line or one spot (a*e - b*d is 0): [1, 0, 0, 0, 1, 0] changes nothing" : "";
}

std::string aspect_problem(const Value& v) {
    double a = v.number();
    return std::isfinite(a) && (a == 0.0 || (a >= 0.1 && a <= 10.0)) ? "" : "must be 0 (taken from the device) or between 0.1 and 10";
}

std::string silence_problem(const Value& v) {
    int64_t ms = v.whole();
    return ms == 0 || (ms >= 50 && ms <= 10000) ? "" : "must be 0 (off) or between 50 and 10000";
}

std::string log_level_problem(const Value& v) {
    log::Level l;
    return log::parse_level(v.text().c_str(), l) ? "" : "must be crit, error, warning, notice, info or debug";
}

std::string listen_problem(const Value& v) {
    return parse_address(v.text()) ? "" : "must be an IPv4 address of this machine (0.0.0.0 for all of them) and a port, like \"0.0.0.0:9480\"";
}

std::string prefix_problem(const Value& v) {
    const std::string& p = v.text();
    if (p.size() <= 64 && osc::address_problem(p).empty() && p.back() != '/') return {};
    return "must look like \"/touch\": a slash, then letters, without a slash at the end";
}

}

bool is_flat_calibration(const Numbers& c) { return c.size() == 6 && std::abs(c[0] * c[4] - c[1] * c[3]) < 1e-6; }

// clang-format off
const std::vector<DeviceSetting>& device_settings() {
    using D = DeviceConfig;
    static const std::vector<DeviceSetting> table = {
        {"label", Kind::text, Effect::live, get(&D::label), [](D& d, const Value& v) { d.label = v.text().empty() ? d.id : v.text(); }, nullptr, 64, nullptr,
         "Label", "What people call it, used in health messages.", {}},
        {"enabled", Kind::flag, Effect::turns_off, get(&D::enabled), set(&D::enabled), nullptr, 0, nullptr,
         "Enabled", "Turned off, the screen sends no touches; its contacts are cancelled.", {}},
        {"rotation", Kind::whole, Effect::remaps, get(&D::rotation), set(&D::rotation), rotation_problem, 0, nullptr,
         "Rotation", "Turns touch positions clockwise to match the display.", {{"values", "[0,90,180,270]"}, {"unit", "\"degrees\""}}},
        {"mirror", Kind::text, Effect::remaps, get(&D::mirror), set(&D::mirror), mirror_problem, 4, nullptr,
         "Mirror", "Flips touch positions after the rotation: x left-right, y top-bottom.", {{"values", "[\"\",\"x\",\"y\",\"xy\"]"}}},
        {"calibration", Kind::numbers, Effect::remaps, get(&D::calibration), set(&D::calibration), calibration_problem, 0, nullptr,
         "Calibration", "Six numbers a b c d e f: x' = a*x + b*y + c, y' = d*x + e*y + f, lining the touch panel up with the display; none for no correction.",
         {{"counts", "[0,6]"}, {"range", "[-100,100]"}}},
        {"aspect", Kind::number, Effect::live, get(&D::aspect), set(&D::aspect), aspect_problem, 0, nullptr,
         "Aspect", "Width / height of the display area; 0 takes it from the device.", {{"values", "[0]"}, {"range", "[0.1,10]"}}},
        {"silence_ms", Kind::whole, Effect::live, get(&D::silence_ms), set(&D::silence_ms), silence_problem, 0, nullptr,
         "Silence cancel", "Cancels the contacts that are down when the screen sends nothing for this long; 0 is off, needed for screens that report only changes.",
         {{"values", "[0]"}, {"range", "[50,10000]"}, {"unit", "\"ms\""}}},
        {"grab", Kind::flag, Effect::reopens, get(&D::grab), set(&D::grab), nullptr, 0, nullptr,
         "Hold exclusively", "Holds the screen so nothing else on the machine acts on its touches.", {}},
        {"match_usb", Kind::text, Effect::reopens, [](const D& d) { return Value(d.match_usb ? d.match_usb->text() : std::string()); },
         [](D& d, const Value& v) { d.match_usb = parse_usb_id(v.text()); }, [](const Value& v) { return usb_id_problem(v.text()); }, 16, "usb",
         "USB id", "The vvvv:pppp of the screen to read, or empty to match by port alone.", {}},
        {"match_serial", Kind::text, Effect::reopens, get(&D::match_serial), set(&D::match_serial), nullptr, 128, "serial",
         "USB serial", "The screen's USB serial, when two screens of one model differ in it.", {}},
        {"match_port", Kind::text, Effect::reopens, get(&D::match_port), set(&D::match_port), nullptr, 64, "port",
         "USB port", "The USB socket the screen is plugged into, such as 3-3, to tell identical screens apart.", {}},
        {"usb_recovery", Kind::flag, Effect::live, get(&D::usb_recovery), set(&D::usb_recovery), nullptr, 0, nullptr,
         "USB recovery",
         "Resets a USB connection the kernel gave up on while the screen is gone, up to 5 times, and never when that would drop other devices.", {}},
    };
    return table;
}

const std::vector<GlobalSetting>& global_settings() {
    static const std::vector<GlobalSetting> table = {
        {"log_level", Kind::text, Effect::live, [](const Config& c) { return Value(c.log.level); }, [](Config& c, const Value& v) { c.log.level = v.text(); },
         log_level_problem, 16, nullptr,
         "Log level", "How much goes into the journal.", {{"values", "[\"crit\",\"error\",\"warning\",\"notice\",\"info\",\"debug\"]"}}},
        {"listen", Kind::text, Effect::restarts, [](const Config& c) { return Value(c.osc.listen.text()); },
         [](Config& c, const Value& v) { c.osc.listen = parse_address(v.text()).value_or(c.osc.listen); }, listen_problem, 21, nullptr,
         "Listen address", "The UDP address and port touch-to-osc takes commands on.", {}},
        {"prefix", Kind::text, Effect::restarts, [](const Config& c) { return Value(c.osc.prefix); }, [](Config& c, const Value& v) { c.osc.prefix = v.text(); },
         prefix_problem, 64, nullptr,
         "Address prefix", "Every OSC address starts with this.", {}},
    };
    return table;
}

// clang-format on

bool differ(const DeviceConfig& a, const DeviceConfig& b) {
    const auto& all = device_settings();
    return std::any_of(all.begin(), all.end(), [&](const DeviceSetting& s) { return s.get(a) != s.get(b); });
}

bool differ(const DeviceConfig& a, const DeviceConfig& b, Effect effect) {
    const auto& all = device_settings();
    return std::any_of(all.begin(), all.end(), [&](const DeviceSetting& s) { return s.effect == effect && s.get(a) != s.get(b); });
}

std::string shown(const Value& v) {
    struct {
        std::string operator()(bool b) const { return b ? "true" : "false"; }
        std::string operator()(int64_t n) const { return std::to_string(n); }
        std::string operator()(double d) const { return number_text(d); }
        std::string operator()(const Numbers& n) const { return "[" + joined(n, number_text) + "]"; }
        std::string operator()(const std::string& s) const { return quoted(s); }
    } text;
    return v.visit(text);
}

}
