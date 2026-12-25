#include "control/packets.h"

#include "core/text.h"

#include <algorithm>
#include <climits>

namespace tto {

namespace {

constexpr size_t kPacketBytes = 1200;
constexpr size_t kBundleHead = 16;

osc::Message as_sent(osc::Message m, bool plain) {
    for (auto& a : m.args) {
        if (auto* s = std::get_if<std::string>(&a)) *s = printable(*s);
        if (auto* h = std::get_if<int64_t>(&a); h && plain) a = int32_t(std::clamp<int64_t>(*h, INT32_MIN, INT32_MAX));
    }
    return m;
}

size_t size_in_bundle(const osc::Message& m) { return osc::encode(m).size() + 4; }

}

Bytes packet(const osc::Message& m, bool plain) { return osc::encode(as_sent(m, plain)); }

std::vector<Bytes> packets(const std::vector<Group>& groups, bool plain, const std::function<osc::Message()>& head) {
    std::vector<Bytes> out;
    std::vector<osc::Message> bundle;
    size_t size = 0, empty = 0;
    auto begin = [&] {
        bundle.clear();
        size = kBundleHead;
        if (head) {
            bundle.push_back(as_sent(head(), plain));
            size += size_in_bundle(bundle[0]);
        }
        empty = bundle.size();
    };
    for (const Group& g : groups) {
        std::vector<osc::Message> next;
        size_t more = 0;
        for (const auto& m : g) {
            next.push_back(as_sent(m, plain));
            more += size_in_bundle(next.back());
        }
        if (bundle.size() > empty && size + more > kPacketBytes) {
            out.push_back(osc::encode_bundle(bundle));
            bundle.clear();
        }
        if (bundle.empty()) begin();
        for (auto& m : next) bundle.push_back(std::move(m));
        size += more;
    }
    if (bundle.size() > empty) out.push_back(osc::encode_bundle(bundle));
    return out;
}

}
