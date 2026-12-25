#include "osc/osc.h"

#include <doctest.h>

#include <string>
#include <vector>

using namespace tto;
using Bytes = std::vector<uint8_t>;

namespace {

Bytes padded(const std::string& s) {
    Bytes out(s.begin(), s.end());
    out.push_back(0);
    while (out.size() % 4) out.push_back(0);
    return out;
}

Bytes operator+(Bytes a, const Bytes& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

Bytes bundle(const std::vector<Bytes>& parts) {
    Bytes out = padded("#bundle") + Bytes{0, 0, 0, 0, 0, 0, 0, 1};
    for (const auto& p : parts) {
        uint32_t n = uint32_t(p.size());
        out = out + Bytes{uint8_t(n >> 24), uint8_t(n >> 16), uint8_t(n >> 8), uint8_t(n)} + p;
    }
    return out;
}

osc::Packet decode(const Bytes& b) { return osc::decode(b.data(), b.size()); }

osc::Unreadable unreadable(const Bytes& b) {
    auto p = decode(b);
    CHECK(p.messages.empty());
    REQUIRE(p.unreadable.size() == 1);
    return p.unreadable[0];
}

}

TEST_CASE("a message of every type survives encode and decode") {
    osc::Message m{"/touch/screen/down", {int32_t(-7), 0.5f, std::string("a text"), int64_t(1792567761176835), 0.1}};
    auto p = decode(osc::encode(m));
    CHECK(p.unreadable.empty());
    REQUIRE(p.messages.size() == 1);
    CHECK(p.messages[0].address == m.address);
    CHECK(p.messages[0].args == m.args);
}

TEST_CASE("the bundle writer produces what the decoder reads, without allocating") {
    uint8_t buf[512];
    osc::Writer w(buf, sizeof buf);
    w.begin_bundle();
    w.begin_message("/touch/screen/down", "iffih");
    w.i(1);
    w.f(0.1f);
    w.f(0.2f);
    w.i(3);
    w.h(4);
    w.end_message();
    w.begin_message("/touch/screen/cancel", "isi");
    w.i(2);
    w.s("resync");
    w.i(3);
    w.end_message();
    REQUIRE(w.ok());
    std::vector<osc::Message> same = {{"/touch/screen/down", {int32_t(1), 0.1f, 0.2f, int32_t(3), int64_t(4)}},
                                      {"/touch/screen/cancel", {int32_t(2), std::string("resync"), int32_t(3)}}};
    CHECK(Bytes(w.data(), w.data() + w.size()) == osc::encode_bundle(same));
}

TEST_CASE("the writer refuses to overrun its buffer") {
    uint8_t buf[40];
    osc::Writer w(buf, sizeof buf);
    w.begin_bundle();
    w.begin_message("/touch/a/very/long/address/indeed", "i");
    w.i(1);
    w.end_message();
    CHECK_FALSE(w.ok());
}

TEST_CASE("nested bundles unpack in order, up to four deep, and one nested deeper takes no other message with it") {
    Bytes in = osc::encode({"/deep", {}});
    for (int depth = 0; depth < 4; ++depth) in = bundle({in});
    CHECK(decode(in).messages.size() == 1);
    auto p = decode(bundle({osc::encode({"/before", {}}), in, osc::encode({"/after", {}})}));
    REQUIRE(p.messages.size() == 2);
    CHECK(p.messages[0].address == "/before");
    CHECK(p.messages[1].address == "/after");
    REQUIRE(p.unreadable.size() == 1);
    CHECK(p.unreadable[0].why.find("nested too deep") != std::string::npos);
}

TEST_CASE("one bad message of a bundle takes no good one with it") {
    Bytes blob = padded("/touch/x") + padded(",b") + Bytes{0, 0, 0, 0};
    auto p = decode(bundle({osc::encode({"/a", {int32_t(1)}}), blob, osc::encode({"/b", {}})}));
    REQUIRE(p.messages.size() == 2);
    CHECK(p.messages[1].address == "/b");
    REQUIRE(p.unreadable.size() == 1);
    CHECK(p.unreadable[0].read.address == "/touch/x");
    CHECK(p.unreadable[0].why.find("argument 1 is a blob (b)") == 0);

    Bytes cut = bundle({osc::encode({"/a", {}}), osc::encode({"/b", {}})});
    cut.resize(cut.size() - 4);
    p = decode(cut);
    REQUIRE(p.messages.size() == 1);
    CHECK(p.messages[0].address == "/a");
    REQUIRE(p.unreadable.size() == 1);
    CHECK(p.unreadable[0].why == "a bundle is cut short");
}

TEST_CASE("an argument of a type that commands do not take is named") {
    const std::pair<char, const char*> types[] = {{'b', "a blob (b)"},      {'m', "a MIDI message (m)"},
                                                  {'c', "a character (c)"}, {'r', "a colour (r)"},
                                                  {'t', "a time tag (t)"},  {'S', "a symbol (S)"},
                                                  {'N', "nil (N)"},         {'I', "an impulse (I)"},
                                                  {'[', "an array ([ ])"},  {'Z', "of a type OSC does not have"}};
    for (const auto& [type, name] : types) {
        const auto u = unreadable(padded("/x") + padded(std::string(",i") + type) + Bytes{0, 0, 0, 1} + Bytes(16));
        CHECK(u.why == std::string("argument 2 is ") + name + ": commands take numbers (i, h, f, d, T, F) and text (s)");
        CHECK(u.read.args.size() == 1);
    }
    for (const char* tags : {",i", ",f", ",h", ",d", ",s"}) CHECK(unreadable(padded("/x") + padded(tags)).why == "the message is cut short or not OSC");
}

TEST_CASE("a message without type tags has no arguments, unless something follows its address") {
    auto p = decode(padded("/touch/ping"));
    REQUIRE(p.messages.size() == 1);
    CHECK(p.messages[0].address == "/touch/ping");
    CHECK(p.messages[0].args.empty());
    auto u = unreadable(padded("/touch/ping") + Bytes{0, 0, 0, 5});
    CHECK(u.read.address == "/touch/ping");
    CHECK(u.why.find("no type tags") != std::string::npos);
}

TEST_CASE("what a message holds before the part that cannot be read is kept, so that it can be answered") {
    std::string tags = ",is";
    Bytes seq = {0, 0, 0, 9};
    auto u = unreadable(padded("/touch/request") + padded(tags + "s") + seq + padded("/touch/device/t/label") + padded(std::string(osc::kMaxText + 1, 'x')));
    REQUIRE(u.read.args.size() == 2);
    CHECK(std::get<int32_t>(u.read.args[0]) == 9);
    CHECK(u.why.find("argument 3 is 4097 characters long") == 0);
    u = unreadable(padded("/touch/request") + padded(tags + "[") + seq + padded("/x"));
    CHECK(u.read.args.size() == 2);
    CHECK(u.why.find("argument 3 is an array ([ ])") == 0);
    u = unreadable(padded("/touch/x") + padded("," + std::string(osc::kMaxArgs + 1, 'T')));
    CHECK(u.why.find("it has 257 arguments: at most 256") == 0);
    CHECK(decode(padded("/touch/x") + padded("," + std::string(osc::kMaxArgs, 'T'))).messages.size() == 1);
    CHECK(decode(osc::encode({"/touch/x", {std::string(osc::kMaxText, 'x')}})).messages.size() == 1);
}

TEST_CASE("an address pattern is told apart from an address that is none") {
    for (const char* a : {"/touch/*/x", "/touch/device/?/x", "/a[b]", "/a{b,c}", "/a{b"}) {
        auto u = unreadable(osc::encode({a, {}}));
        CHECK(u.read.address == a);
        CHECK(u.why.find("address patterns") == 0);
    }
    CHECK(osc::address_problem("/touch/screen-1/x_y").empty());
    for (const char* a : {"", "touch", "/a b", "/a#b", "/a,b", "/\x01", "/\xc3\xbc"}) CHECK(osc::address_problem(a).find("an address is a slash") == 0);
    CHECK_FALSE(osc::address_problem("/" + std::string(512, 'a')).empty());
}

TEST_CASE("bytes that are not OSC give one unreadable message without an address") {
    Bytes good = osc::encode({"/touch/ping", {int32_t(1)}});
    good.pop_back();
    for (const Bytes& b : {Bytes{}, Bytes{'x'}, Bytes{'x', 'y', 'z', 'w'}, good}) CHECK(unreadable(b).read.address.empty());
    auto u = unreadable(padded("ping") + padded(","));
    CHECK(u.read.address == "ping");
    CHECK(u.why.find("an address is a slash") == 0);
    CHECK(unreadable(padded("/p\x01ng") + padded(",")).read.address.empty());
}
