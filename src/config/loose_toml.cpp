#include "config/loose_toml.h"

#include "core/text.h"

#include <toml++/toml.hpp>

#include <cctype>
#include <optional>
#include <vector>

namespace tto {

namespace {

using Found = std::map<std::string, std::string>;

void flatten(const toml::table& t, const std::string& under, Found& out) {
    for (auto&& [k, node] : t) {
        const std::string key = under + std::string(k.str());
        if (const auto* sub = node.as_table()) flatten(*sub, key + ".", out);
        else if (const auto* s = node.as_string()) out[key] = s->get();
        else if (const auto* b = node.as_boolean()) out[key] = b->get() ? "true" : "false";
        else if (const auto* i = node.as_integer()) out[key] = std::to_string(i->get());
    }
}

struct Line {
    const std::string& s;
    size_t at = 0;

    char next() const { return at < s.size() ? s[at] : '\0'; }
    void blanks() {
        while (next() == ' ' || next() == '\t' || next() == '\r') ++at;
    }
    bool over() {
        blanks();
        return !next() || next() == '#';
    }
    bool skip(char c) {
        blanks();
        if (next() != c) return false;
        ++at;
        return true;
    }
    // one with an escape in it is left alone rather than read wrongly
    std::optional<std::string> quoted_piece() {
        const char q = next();
        size_t end = s.find(q, at + 1);
        if (end == std::string::npos) return std::nullopt;
        std::string in = s.substr(at + 1, end - at - 1);
        if (q == '"' && in.find('\\') != std::string::npos) return std::nullopt;
        at = end + 1;
        return in;
    }
    std::optional<std::string> piece(const char* also) {
        blanks();
        if (next() == '"' || next() == '\'') return quoted_piece();
        size_t from = at;
        while (std::isalnum((unsigned char)next()) || (next() && std::string(also).find(next()) != std::string::npos)) ++at;
        return at > from ? std::optional<std::string>(s.substr(from, at - from)) : std::nullopt;
    }
    std::optional<std::string> key() {
        std::string out;
        do {
            auto p = piece("_-");
            if (!p) return std::nullopt;
            out += (out.empty() ? "" : ".") + *p;
        } while (skip('.'));
        return out;
    }
};

Found line_by_line(const std::string& text) {
    Found out;
    std::optional<std::string> table = "";
    for (const std::string& one : split(text, '\n')) {
        Line l{one};
        if (l.over()) continue;
        if (l.skip('[')) {
            auto name = l.key();
            table = name && l.skip(']') && l.over() ? std::optional<std::string>(*name + ".") : std::nullopt;
            continue;
        }
        auto key = l.key();
        if (!table || !key || !l.skip('=')) continue;
        auto value = l.piece("_-+.:");
        if (value && l.over()) out[*table + *key] = *value;
    }
    return out;
}

}

std::map<std::string, std::string> loose_values(const std::string& text) {
    try {
        Found out;
        flatten(toml::parse(text), "", out);
        return out;
    } catch (const toml::parse_error&) {
        return line_by_line(text);
    }
}

}
