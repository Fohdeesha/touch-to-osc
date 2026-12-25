#include "config/strict_toml.h"

#include "core/names.h"
#include "core/text.h"

#include <algorithm>
#include <cmath>
#include <sstream>

namespace tto {

namespace {

// numbers written as 90.0 are whole numbers too; one too large for any setting stays too large
std::optional<int64_t> whole_of(const toml::node& n) {
    if (const auto* i = n.as_integer()) return i->get();
    const auto* f = n.as_floating_point();
    if (!f || std::isnan(f->get()) || (std::isfinite(f->get()) && f->get() != std::floor(f->get()))) return std::nullopt;
    return int64_t(std::clamp(f->get(), -1e15, 1e15));
}

std::optional<double> number_of(const toml::node& n) {
    if (const auto* i = n.as_integer()) return double(i->get());
    const auto* f = n.as_floating_point();
    return f && std::isfinite(f->get()) ? std::optional<double>(f->get()) : std::nullopt;
}

}

Result<toml::table> parse_toml(const std::string& text, const std::string& source) {
    try {
        return toml::parse(text, source);
    } catch (const toml::parse_error& e) {
        std::ostringstream os;
        os << source << ":" << e.source().begin.line << ":" << e.source().begin.column << ": " << e.description();
        return err(os.str());
    }
}

std::string plain_toml(const toml::table& t) {
    std::ostringstream os;
    os << toml::toml_formatter{t, toml::toml_formatter::default_flags &
                                      ~(toml::format_flags::allow_literal_strings | toml::format_flags::allow_multi_line_strings)};
    return os.str();
}

StrictTable::StrictTable(const toml::node* n, std::string path) : t_(n ? n->as_table() : nullptr), path_(std::move(path)) {
    if (!t_) fail("", "must be a table");
}

const toml::node* StrictTable::take(const std::string& key) {
    if (!has(asked_, key)) asked_.push_back(key);
    return t_ ? t_->get(key) : nullptr;
}

std::vector<std::string> StrictTable::keys() {
    std::vector<std::string> out;
    if (t_) {
        for (auto&& [k, v] : *t_) {
            (void)v;
            out.emplace_back(k.str());
        }
    }
    asked_ = out;
    return out;
}

bool StrictTable::text(const std::string& key, std::string& out, size_t max_len, bool allow_empty) {
    const toml::node* n = take(key);
    if (!n) return false;
    if (!n->is_string()) return fail(key, "must be a string");
    const std::string& s = n->as_string()->get();
    if (!check(key, text_problem(s, max_len))) return false;
    if (s.empty() && !allow_empty) return fail(key, "must not be empty");
    out = s;
    return ok();
}

bool StrictTable::flag(const std::string& key, bool& out) {
    const toml::node* n = take(key);
    if (!n) return false;
    if (!n->is_boolean()) return fail(key, "must be true or false");
    out = n->as_boolean()->get();
    return ok();
}

bool StrictTable::texts(const std::string& key, std::vector<std::string>& out, size_t max_items, size_t max_len) {
    const toml::node* n = take(key);
    if (!n) return false;
    if (!n->is_array()) return fail(key, "must be a list of strings");
    const toml::array& a = *n->as_array();
    if (a.size() > max_items) return fail(key, "has too many entries (at most " + std::to_string(max_items) + ")");
    std::vector<std::string> items;
    for (auto&& e : a) {
        if (!e.is_string() || e.as_string()->get().empty()) return fail(key, "must be a list of non-empty strings");
        const std::string& s = e.as_string()->get();
        if (std::string p = text_problem(s, max_len); !p.empty()) return fail(key, "its " + ordinal(items.size() + 1) + " entry " + p);
        items.push_back(s);
    }
    out = std::move(items);
    return ok();
}

std::optional<Value> StrictTable::value(const std::string& key, Kind kind, size_t max_len) {
    const toml::node* n = take(key);
    if (!n) return std::nullopt;
    auto refuse = [&](const char* what) {
        fail(key, what);
        return std::nullopt;
    };
    switch (kind) {
    case Kind::text: {
        std::string s;
        return text(key, s, max_len) ? std::optional<Value>(Value(s)) : std::nullopt;
    }
    case Kind::flag: {
        bool b = false;
        return flag(key, b) ? std::optional<Value>(Value(b)) : std::nullopt;
    }
    case Kind::whole: {
        auto v = whole_of(*n);
        if (!v) return refuse(n->is_number() ? "must be a whole number" : "must be a number");
        return Value(*v);
    }
    case Kind::number: {
        auto v = number_of(*n);
        if (!v) return refuse("must be a number");
        return Value(*v);
    }
    case Kind::numbers: {
        if (!n->is_array()) return refuse("must be a list of numbers");
        Numbers all;
        for (auto&& e : *n->as_array()) {
            auto v = number_of(e);
            if (!v) return refuse("must be a list of numbers");
            all.push_back(*v);
        }
        return Value(std::move(all));
    }
    }
    return std::nullopt;
}

std::string StrictTable::where(const std::string& key) const {
    if (key.empty()) return path_.empty() ? "the file" : path_;
    if (path_.empty()) return key;
    return path_ + (path_.find(' ') != std::string::npos ? ": " : ".") + key;
}

bool StrictTable::fail(const std::string& key, const std::string& what) {
    if (error_.empty()) error_ = where(key) + ": " + what;
    return false;
}

void StrictTable::finish() {
    if (!ok() || !t_) return;
    for (auto&& [k, v] : *t_) {
        (void)v;
        std::string key(k.str());
        if (has(asked_, key)) continue;
        std::string shown = printable(key.substr(0, 64));
        fail(shown, "unknown key" + did_you_mean(shown, asked_));
        return;
    }
}

void StrictTable::table(const std::string& key, const std::function<void(StrictTable&)>& read) {
    const toml::node* n = take(key);
    if (!n) return;
    StrictTable t(n, where(key));
    if (t.ok()) read(t);
    t.finish();
    adopt(t.error());
}

void StrictTable::tables(const std::string& key, size_t max_items, const std::function<std::string(const toml::node&, size_t)>& name_of,
                         const std::function<void(StrictTable&)>& read) {
    const toml::node* n = take(key);
    if (!n) return;
    if (!n->is_array() || (!n->is_array_of_tables() && !n->as_array()->empty())) {
        fail(key, "must be a list of tables, each under a line [[" + key + "]]");
        return;
    }
    const toml::array& all = *n->as_array();
    if (all.size() > max_items) {
        fail(key, "at most " + std::to_string(max_items) + " allowed");
        return;
    }
    size_t place = 0;
    for (auto&& e : all) {
        StrictTable t(&e, name_of(e, ++place));
        if (t.ok()) read(t);
        t.finish();
        adopt(t.error());
        if (!ok()) return;
    }
}

void read_destination(StrictTable& t, DestinationConfig& d) {
    std::string address;
    if (t.text("address", address, 64) && !t.check("address", destination_problem(address))) return;
    if (auto a = parse_address(address)) d.address = *a;
    else if (t.ok()) t.fail("address", "is missing: give the receiver as \"IP:PORT\"");
    t.flag("touches", d.touches);
    t.flag("status", d.status);
    t.flag("plain", d.plain);
    if (t.ok() && !d.touches && !d.status) t.fail("", "sends nothing: set touches or status (or both) to true");
}

}
