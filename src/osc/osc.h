#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <variant>
#include <vector>

namespace tto::osc {

using Arg = std::variant<int32_t, float, std::string, int64_t, double>;

struct Message {
    std::string address;
    std::vector<Arg> args;
};

std::vector<uint8_t> encode(const Message& m);
std::vector<uint8_t> encode_bundle(const std::vector<Message>& msgs);

constexpr size_t kMaxArgs = 256;
constexpr size_t kMaxText = 4096;

struct Unreadable {
    Message read;
    std::string why;
};

struct Packet {
    std::vector<Message> messages;
    std::vector<Unreadable> unreadable;
};

Packet decode(const uint8_t* data, size_t len);

std::string address_problem(const std::string& a);

class Writer {
public:
    Writer(uint8_t* buf, size_t cap) : buf_(buf), cap_(cap) {}

    void begin_bundle();
    void begin_message(const char* address, const char* tags);
    void i(int32_t v) { be32(uint32_t(v)); }
    void f(float v);
    void h(int64_t v);
    void s(const char* v) { padded(v); }
    void end_message();

    bool ok() const { return ok_; }
    size_t size() const { return pos_; }
    const uint8_t* data() const { return buf_; }

private:
    void put(const void* p, size_t n);
    void padded(const char* str);
    void be32(uint32_t v);

    uint8_t* buf_;
    size_t cap_;
    size_t pos_ = 0;
    size_t size_at_ = 0;
    bool ok_ = true;
};

}
