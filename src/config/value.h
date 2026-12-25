#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace tto {

using Numbers = std::vector<double>;

enum class Kind { flag, whole, number, numbers, text };

class Value {
public:
    explicit Value(bool v) : v_(v) {}
    explicit Value(int v) : v_(int64_t(v)) {}
    explicit Value(int64_t v) : v_(v) {}
    explicit Value(double v) : v_(v) {}
    explicit Value(Numbers v) : v_(std::move(v)) {}
    explicit Value(std::string v) : v_(std::move(v)) {}
    // without this one a text literal would quietly become a flag
    explicit Value(const char* v) : v_(std::string(v)) {}

    bool flag() const { return std::get<bool>(v_); }
    int64_t whole() const { return std::get<int64_t>(v_); }
    double number() const { return std::get<double>(v_); }
    const Numbers& numbers() const { return std::get<Numbers>(v_); }
    const std::string& text() const { return std::get<std::string>(v_); }

    template <typename F>
    decltype(auto) visit(F&& f) const {
        return std::visit(std::forward<F>(f), v_);
    }

    bool operator==(const Value& o) const { return v_ == o.v_; }
    bool operator!=(const Value& o) const { return !(*this == o); }

private:
    std::variant<bool, int64_t, double, Numbers, std::string> v_;
};

std::string shown(const Value& v);

}
