#include "control/status_feed.h"

#include <algorithm>
#include <climits>

namespace tto {

int32_t next_number(int32_t n) { return n == INT32_MAX ? 1 : n + 1; }

std::vector<Group> StatusFeed::changed(const std::vector<StatusPart>& now, bool everything) {
    std::vector<bool> news;
    bool health = false;
    for (const auto& part : now) {
        bool any = everything;
        for (const auto& m : part.messages) {
            Bytes b = osc::encode(m);
            Bytes& last = last_[m.address];
            any = any || last != b;
            last = std::move(b);
        }
        news.push_back(any);
        health = health || (any && part.health);
    }
    std::vector<Group> out;
    for (size_t i = 0; i < now.size(); ++i) {
        if (news[i] || (health && now[i].health)) out.push_back(now[i].messages);
    }
    return out;
}

void StatusFeed::send_numbered(const std::vector<Group>& groups, const std::vector<Target>& but) {
    std::vector<Target> to;
    for (const auto& t : receivers_.all()) {
        if (t.wants.status && std::none_of(but.begin(), but.end(), [&](const Target& b) { return b.to == t.to; })) to.push_back(t);
    }
    if (groups.empty() || to.empty()) return;
    const auto number = [this] {
        number_ = next_number(number_);
        return osc::Message{number_address_, {number_}};
    };
    const auto bundles = packets(groups, false, number);
    for (const auto& t : to) {
        for (const auto& b : bundles) receivers_.send(t, b);
    }
}

void StatusFeed::send_changes(const std::vector<StatusPart>& now, bool everything) {
    if (!receivers_.any_wants_status()) {
        last_.clear();
        return;
    }
    send_numbered(changed(now, everything), {});
}

void StatusFeed::send_all_to(const std::vector<Target>& to, bool are_new, const std::vector<StatusPart>& now, const std::vector<Group>& extra) {
    send_numbered(changed(now, false), are_new ? to : std::vector<Target>());
    std::vector<Group> all;
    for (const auto& part : now) all.push_back(part.messages);
    all.insert(all.end(), extra.begin(), extra.end());
    for (const auto& t : to) {
        for (const auto& b : packets(all, t.wants.plain, [this] { return osc::Message{number_address_, {number_}}; })) receivers_.answer_only(t.to, b);
    }
}

}
