#pragma once

#include "config/setting.h"
#include "config/value.h"
#include "core/result.h"
#include "osc/osc.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace tto {

// counts up with every change of what goes over the wire; OSC.md describes it
constexpr int32_t kOscApi = 7;

using Args = std::vector<osc::Arg>;

bool fits(const std::vector<std::string>& parts, const char* pattern);
// Whether touch-to-osc sends it and never takes it: what arrives under such an address is passed on or sent back by something that
// got it. The status is not in here, as its settings are set at the addresses it reports them on.
bool is_only_sent(const std::string& after_prefix);

std::optional<int64_t> whole_number(const osc::Arg& a);
std::optional<double> number(const osc::Arg& a);
const std::string* only_text(const Args& args);

Result<Value> read_value(const Args& args, const char* name, Kind kind, size_t max_length);
template <typename T>
Result<Value> read_setting(const Args& args, const Setting<T>& s) {
    auto v = read_value(args, s.name, s.kind, s.max_length);
    if (!v || !s.problem) return v;
    std::string p = s.problem(*v);
    return p.empty() ? v : Result<Value>(err(std::string(s.name) + " " + p));
}
Args as_args(const Value& v);
std::string as_said(const Value& v);

}
