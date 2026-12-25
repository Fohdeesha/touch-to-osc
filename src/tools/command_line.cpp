#include "tools/command_line.h"

#include "core/names.h"
#include "core/text.h"

#include <algorithm>
#include <cstdlib>

namespace tto {

namespace {

constexpr int kUsualTouchSeconds = 30;
constexpr int kMaxTouchSeconds = 600;

struct Option {
    enum class Takes { nothing, maybe_a_value, a_value, the_rest };
    const char* name;
    Takes takes;
    std::optional<CommandLine::Mode> mode;
};

const std::vector<Option>& options() {
    using Mode = CommandLine::Mode;
    using Takes = Option::Takes;
    static const std::vector<Option> all = {
        {"config", Takes::a_value, std::nullopt},      {"check-config", Takes::maybe_a_value, Mode::check_config},
        {"list", Takes::nothing, Mode::list},          {"all", Takes::nothing, std::nullopt},
        {"touch", Takes::maybe_a_value, std::nullopt}, {"dump", Takes::maybe_a_value, Mode::dump},
        {"status", Takes::nothing, Mode::status},      {"send", Takes::the_rest, Mode::send},
        {"version", Takes::nothing, Mode::version},    {"help", Takes::nothing, Mode::help},
    };
    return all;
}

const Option* find_option(const std::string& name) {
    auto o = std::find_if(options().begin(), options().end(), [&](const Option& x) { return name == x.name; });
    return o == options().end() ? nullptr : &*o;
}

std::optional<int> seconds(const std::string& s) {
    if (s.empty()) return kUsualTouchSeconds;
    if (s.size() > 3 || s.find_first_not_of("0123456789") != std::string::npos) return std::nullopt;
    const int n = std::atoi(s.c_str());
    return n >= 1 && n <= kMaxTouchSeconds ? std::optional<int>(n) : std::nullopt;
}

}

Result<CommandLine> read_command_line(const std::vector<std::string>& args) {
    CommandLine out;
    std::vector<std::string> given;
    std::string mode_name;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string arg = args[i] == "-h" ? "--help" : args[i];
        if (!starts_with(arg, "--")) return err("unexpected argument \"" + arg + "\"");
        const size_t eq = arg.find('=');
        const std::string name = arg.substr(2, eq == std::string::npos ? std::string::npos : eq - 2);
        const Option* o = find_option(name);
        if (!o) {
            std::vector<std::string> known;
            for (const auto& x : options()) known.push_back(x.name);
            const std::string near = closest_name(name, known);
            return err("unknown option --" + name + (near.empty() ? "" : " (did you mean --" + near + "?)"));
        }
        if (has(given, name)) return err("--" + name + " is given twice");
        given.push_back(name);
        std::string value = eq == std::string::npos ? std::string() : arg.substr(eq + 1);
        if (o->takes == Option::Takes::nothing && eq != std::string::npos) return err("--" + name + " takes no value");
        if (o->takes == Option::Takes::the_rest) {
            if (eq != std::string::npos) out.words.push_back(value);
            out.words.insert(out.words.end(), args.begin() + long(i) + 1, args.end());
            i = args.size();
        } else if (o->takes != Option::Takes::nothing && eq == std::string::npos && i + 1 < args.size() && !starts_with(args[i + 1], "-")) {
            value = args[++i];
        }
        if (o->takes == Option::Takes::a_value && value.empty()) return err("--" + name + " needs a value: --" + name + "=FILE");
        if (o->mode) {
            if (!mode_name.empty()) return err("--" + mode_name + " and --" + name + " do not go together");
            mode_name = name;
            out.mode = *o->mode;
        }
        if (name == "all") out.all = true;
        if (name == "dump") out.device = value;
        if (name == "touch") {
            out.touch_seconds = seconds(value);
            if (!out.touch_seconds)
                return err("--touch takes the seconds to wait, 1-" + std::to_string(kMaxTouchSeconds) + " (" + std::to_string(kUsualTouchSeconds) +
                           " by default)");
        }
        if (name == "config" || (name == "check-config" && !value.empty())) {
            if (out.config_given) return err("two config files are given: " + out.config + " and " + value);
            out.config = value;
            out.config_given = true;
        }
    }
    for (const char* with_list : {"all", "touch"}) {
        if (has(given, with_list) && out.mode != CommandLine::Mode::list && out.mode != CommandLine::Mode::help)
            return err(std::string("--") + with_list + " goes with --list");
    }
    if (out.all && out.touch_seconds) return err("--all and --touch do not go together");
    return out;
}

void print_usage(FILE* to) {
    std::fprintf(to,
                 "usage: touch-to-osc [--config=FILE]       run (default %s)\n"
                 "       touch-to-osc --check-config[=FILE]  check a config file and its saved settings, and exit\n"
                 "       touch-to-osc --list [--all] [--config=FILE]  list the touchscreens (--all: every input device) and\n"
                 "                                           what the config makes of them\n"
                 "       touch-to-osc --list --touch[=SECONDS]  wait for a touch on a screen no device reads, and name it\n"
                 "       touch-to-osc --dump[=ID] [--config=FILE]  print what a configured device's touches become\n"
                 "       touch-to-osc --status [--config=FILE]  show the running service's health, screens and settings\n"
                 "       touch-to-osc [--config=FILE] --send ADDRESS [VALUE...]  send it one command, such as\n"
                 "                                           --send device/screen/rotation 90 (s:TEXT sends a number as text)\n"
                 "       touch-to-osc --version | --help\n"
                 "\n"
                 "Exit codes: 0 good or a clean stop, 1 wrong command line (--dump: no such device, or its screen is not there\n"
                 "or cannot be read; --list --touch: nothing was touched), 2 config refused, 3 the listen port cannot be used,\n"
                 "4 internal error, 5 (--check-config) the config is good but its saved settings are refused, 6 (--status,\n"
                 "--send) no answer, or the command was refused.\n"
                 "More in /usr/share/doc/touch-to-osc/README.md.\n",
                 CommandLine().config.c_str());
}

}
