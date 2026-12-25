#include "core/text.h"

#include <algorithm>
#include <cstdio>

namespace tto {

std::string printable(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        if (c < 0x20 || c >= 0x7f) c = '?';
    }
    return out;
}

std::string quoted(const std::string& s) { return "\"" + s + "\""; }

std::string number_text(double v) {
    char b[32];
    std::snprintf(b, sizeof b, "%g", v);
    return b;
}

std::string counted(uint64_t n, const std::string& thing) { return std::to_string(n) + " " + thing + plural(n); }

std::string ordinal(size_t n) {
    const char* end = "th";
    if (n % 100 < 11 || n % 100 > 13) end = n % 10 == 1 ? "st" : n % 10 == 2 ? "nd" : n % 10 == 3 ? "rd" : "th";
    return std::to_string(n) + end;
}

std::vector<std::string> split(const std::string& s, char at) {
    std::vector<std::string> out;
    size_t pos = 0;
    for (;;) {
        size_t end = s.find(at, pos);
        out.push_back(s.substr(pos, end == std::string::npos ? std::string::npos : end - pos));
        if (end == std::string::npos) return out;
        pos = end + 1;
    }
}

bool has(const std::vector<std::string>& v, const std::string& s) { return std::find(v.begin(), v.end(), s) != v.end(); }

bool starts_with(const std::string& s, const std::string& start) { return s.compare(0, start.size(), start) == 0; }

std::string joined(const std::vector<std::string>& items, const char* between) {
    return joined(items, [](const std::string& s) -> const std::string& { return s; }, between);
}

}
