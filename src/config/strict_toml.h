#pragma once

#include "config/setting.h"
#include "config/value.h"
#include "core/result.h"

#include <toml++/toml.hpp>

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace tto {

Result<toml::table> parse_toml(const std::string& text, const std::string& source);

// every string as one quoted line with escapes: the writer's raw ''' form cannot hold text with ''' in it,
// and its multi-line form drops a leading newline
std::string plain_toml(const toml::table& t);

class StrictTable {
public:
    StrictTable(const toml::node* n, std::string path);

    bool holds(const std::string& key) const { return t_ && t_->get(key); }
    const toml::node* take(const std::string& key);
    std::vector<std::string> keys();

    bool text(const std::string& key, std::string& out, size_t max_len, bool allow_empty = true);
    bool flag(const std::string& key, bool& out);
    bool texts(const std::string& key, std::vector<std::string>& out, size_t max_items, size_t max_len);
    std::optional<Value> value(const std::string& key, Kind kind, size_t max_len);
    template <typename T>
    std::optional<Value> setting(const std::string& key, const Setting<T>& s) {
        std::optional<Value> v = value(key, s.kind, s.max_length);
        if (v && s.problem && !check(key, s.problem(*v))) return std::nullopt;
        return v;
    }

    bool check(const std::string& key, const std::string& problem) { return problem.empty() ? ok() : fail(key, problem); }
    bool fail(const std::string& key, const std::string& what);
    void finish();
    void adopt(const std::string& e) {
        if (error_.empty()) error_ = e;
    }

    void table(const std::string& key, const std::function<void(StrictTable&)>& read);
    void tables(const std::string& key, size_t max_items, const std::function<std::string(const toml::node&, size_t)>& name_of,
                const std::function<void(StrictTable&)>& read);

    bool ok() const { return error_.empty(); }
    const std::string& error() const { return error_; }

private:
    std::string where(const std::string& key) const;

    const toml::table* t_;
    std::string path_;
    std::vector<std::string> asked_;
    std::string error_;
};

void read_destination(StrictTable& t, DestinationConfig& d);

}
