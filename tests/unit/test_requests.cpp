#include "control/requests.h"

#include "support.h"

using namespace tto;

using Outcome = Leases::Outcome;
using Lookup = KeptReplies::Lookup;

TEST_CASE("leases: added, renewed, the ninth refused, expired") {
    Leases l;
    const Nanos now = 1000 * kSec;
    for (int i = 0; i < 8; ++i) CHECK(l.subscribe({"10.0.0.1", uint16_t(2000 + i)}, 10, now, {}) == Outcome::added);
    CHECK(l.subscribe({"10.0.0.1", 2000}, 10, now + 5 * kSec, {true, false, true}) == Outcome::renewed);
    CHECK(l.subscribe({"10.0.0.2", 2000}, 10, now, {}) == Outcome::full);
    CHECK(l.expire(now + 11 * kSec).size() == 7);
    REQUIRE(l.all().size() == 1);
    CHECK(l.all()[0].to == Address{"10.0.0.1", 2000});
    CHECK(l.all()[0].wants == Wants{true, false, true});
    CHECK(l.all()[0].seconds_left(now + 11 * kSec) == 4);
    CHECK(l.all()[0].seconds_left(now + 14 * kSec + 1) == 1);
    CHECK(l.all()[0].seconds_left(now + 15 * kSec) == 0);
    REQUIRE(l.find({"10.0.0.1", 2000}));
    CHECK_FALSE(l.find({"10.0.0.1", 2001}));
    CHECK(l.unsubscribe({"10.0.0.1", 2000}));
    CHECK_FALSE(l.unsubscribe({"10.0.0.1", 2000}));
    CHECK(l.all().empty());
}

TEST_CASE("leases: those of one host end together, the others stay in order") {
    Leases l;
    const Nanos now = kSec;
    for (const char* ip : {"10.0.0.1", "10.0.0.2", "10.0.0.1", "10.0.0.3"}) l.subscribe({ip, uint16_t(5000 + l.all().size())}, 10, now, {});
    const auto ended = l.end_of_host("10.0.0.1");
    REQUIRE(ended.size() == 2);
    CHECK(ended[0].to.port == 5000);
    CHECK(ended[1].to.port == 5002);
    REQUIRE(l.all().size() == 2);
    CHECK(l.all()[0].to.ip == "10.0.0.2");
    CHECK(l.all()[1].to.ip == "10.0.0.3");
}

TEST_CASE("what a lease wants, in the words of a subscribe") {
    CHECK(Wants{}.text() == "all");
    CHECK(Wants{true, false, false}.text() == "touches");
    CHECK(Wants{false, true, true}.text() == "status plain");
    CHECK(Wants{true, true, true}.text() == "all plain");
}

TEST_CASE("kept replies: an exact repeat is found, another command with the same seq conflicts, both expire") {
    KeptReplies k;
    const Address p{"10.0.0.1", 4000};
    const std::vector<uint8_t> a = {1, 2, 3}, b = {4, 5, 6};
    const Nanos now = 50 * kSec;
    KeptReplies::Reply got;
    CHECK(k.find(p, 7, a, now, &got) == Lookup::none);
    k.keep(p, 7, a, {true, "a note"}, now);
    CHECK(k.find(p, 7, a, now + kSec, &got) == Lookup::repeat);
    CHECK(got.ok);
    CHECK(got.note == "a note");
    CHECK(k.find(p, 7, b, now + kSec, &got) == Lookup::conflict);
    CHECK(k.find(p, 8, a, now + kSec, &got) == Lookup::none);
    CHECK(k.find({"10.0.0.1", 4001}, 7, a, now + kSec, &got) == Lookup::none);
    CHECK(k.find(p, 7, a, now + 31 * kSec, &got) == Lookup::none);
}

TEST_CASE("kept replies: each host has 64 of its own, however much another one sends") {
    KeptReplies k;
    KeptReplies::Reply got;
    const Address quiet{"10.0.0.1", 4000}, busy{"10.0.0.2", 4000};
    k.keep(quiet, 1, {1}, {true, ""}, kSec);
    for (int i = 0; i < 200; ++i) k.keep(busy, i, {uint8_t(i)}, {true, ""}, kSec);
    CHECK(k.find(quiet, 1, {1}, kSec, &got) == Lookup::repeat);
    CHECK(k.find(busy, 135, {135}, kSec, &got) == Lookup::none);
    CHECK(k.find(busy, 136, {136}, kSec, &got) == Lookup::repeat);
}

TEST_CASE("kept replies: made-up senders push out the host that was quiet for longest, not the memory") {
    KeptReplies k;
    KeptReplies::Reply got;
    for (int i = 0; i < 1000; ++i) k.keep({"10.0." + std::to_string(i / 250) + "." + std::to_string(i % 250), 4000}, 1, {1}, {true, ""}, kSec + i);
    CHECK(k.find({"10.0.0.0", 4000}, 1, {1}, kSec + 1000, &got) == Lookup::none);
    CHECK(k.find({"10.0.3.249", 4000}, 1, {1}, kSec + 1000, &got) == Lookup::repeat);
    CHECK(k.find({"10.0.3.0", 4000}, 1, {1}, kSec + 1000, &got) == Lookup::repeat);
}
