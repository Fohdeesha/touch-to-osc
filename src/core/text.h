#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace tto {

std::string printable(const std::string& s);
std::string quoted(const std::string& s);
std::string number_text(double v);
std::string counted(uint64_t n, const std::string& thing);
std::string ordinal(size_t n);
std::vector<std::string> split(const std::string& s, char at);
bool has(const std::vector<std::string>& v, const std::string& s);
bool starts_with(const std::string& s, const std::string& start);

inline const char* plural(uint64_t n) { return n == 1 ? "" : "s"; }

template <typename List, typename Text>
std::string joined(const List& items, Text&& text, const char* between = ", ") {
    std::string out;
    bool first = true;
    for (const auto& i : items) {
        if (!first) out += between;
        first = false;
        out += text(i);
    }
    return out;
}

std::string joined(const std::vector<std::string>& items, const char* between = ", ");

}
