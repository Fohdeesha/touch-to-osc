#include "control/wire.h"

#include "core/text.h"

#include <algorithm>
#include <climits>
#include <cmath>

namespace tto {

bool fits(const std::vector<std::string>& parts, const char* pattern) {
    const auto wanted = split(pattern, '/');
    return std::equal(parts.begin(), parts.end(), wanted.begin(), wanted.end(), [](const std::string& p, const std::string& w) { return w == "*" || p == w; });
}

bool is_only_sent(const std::string& after_prefix) {
    static const char* const patterns[] = {"*/down",
                                           "*/move",
                                           "*/up",
                                           "*/cancel",
                                           "alive",
                                           "bye",
                                           "event",
                                           "error",
                                           "reply",
                                           "subscribed",
                                           "unsubscribed",
                                           "here",
                                           "pong",
                                           "status_gen",
                                           "identified",
                                           "describe/item",
                                           "describe/done",
                                           "device/*/active",
                                           "device/*/calibration/touch",
                                           "device/*/calibration/fitted"};
    const auto parts = split(after_prefix, '/');
    return std::any_of(std::begin(patterns), std::end(patterns), [&](const char* p) { return fits(parts, p); });
}

std::optional<double> number(const osc::Arg& a) {
    if (auto i = std::get_if<int32_t>(&a)) return double(*i);
    if (auto h = std::get_if<int64_t>(&a)) return double(*h);
    double v = NAN;
    if (auto f = std::get_if<float>(&a)) v = double(*f);
    if (auto d = std::get_if<double>(&a)) v = *d;
    return std::isfinite(v) ? std::optional<double>(v) : std::nullopt;
}

std::optional<int64_t> whole_number(const osc::Arg& a) {
    if (auto h = std::get_if<int64_t>(&a)) return *h;
    auto v = number(a);
    // up to where every whole number still has its own floating-point one
    return v && std::floor(*v) == *v && std::abs(*v) <= 9007199254740992.0 ? std::optional<int64_t>(int64_t(*v)) : std::nullopt;
}

const std::string* only_text(const Args& args) { return args.size() == 1 ? std::get_if<std::string>(&args[0]) : nullptr; }

Result<Value> read_value(const Args& args, const char* name, Kind kind, size_t max_length) {
    auto refuse = [&](const std::string& what) { return err(std::string(name) + " " + what); };
    const auto whole = args.size() == 1 ? whole_number(args[0]) : std::nullopt;
    switch (kind) {
    case Kind::flag:
        if (!whole || (*whole != 0 && *whole != 1)) return refuse("needs 0 or 1");
        return Value(*whole == 1);
    case Kind::whole:
        if (!whole) return refuse("needs one whole number");
        return Value(*whole);
    case Kind::number: {
        const auto v = args.size() == 1 ? number(args[0]) : std::nullopt;
        if (!v) return refuse("needs one number");
        return Value(*v);
    }
    case Kind::numbers: {
        Numbers all;
        for (const auto& a : args) {
            const auto v = number(a);
            if (!v) return refuse("takes numbers only");
            all.push_back(*v);
        }
        return Value(std::move(all));
    }
    case Kind::text: {
        const std::string* s = only_text(args);
        if (!s) return refuse("needs one string");
        if (std::string p = text_problem(*s, max_length); !p.empty()) return refuse(p);
        return Value(*s);
    }
    }
    return refuse("cannot be set");
}

Args as_args(const Value& v) {
    struct {
        Args operator()(bool b) const { return {int32_t(b ? 1 : 0)}; }
        Args operator()(int64_t n) const { return {int32_t(std::clamp<int64_t>(n, INT32_MIN, INT32_MAX))}; }
        Args operator()(double d) const { return {float(d)}; }
        Args operator()(const Numbers& all) const {
            Args out;
            for (double d : all) out.emplace_back(float(d));
            return out;
        }
        Args operator()(const std::string& s) const { return {s}; }
    } args;
    return v.visit(args);
}

std::string as_said(const Value& v) {
    struct {
        std::string operator()(bool b) const { return b ? "1" : "0"; }
        std::string operator()(int64_t n) const { return std::to_string(n); }
        std::string operator()(double d) const { return number_text(d); }
        std::string operator()(const Numbers& all) const { return all.empty() ? "none" : joined(all, number_text, " "); }
        std::string operator()(const std::string& s) const { return quoted(s); }
    } text;
    return v.visit(text);
}

}
