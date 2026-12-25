#include "input/claims.h"

#include <algorithm>
#include <utility>

namespace tto {

namespace {

int says(const DeviceConfig& d) { return (d.match_port.empty() ? 0 : 4) + (d.match_serial.empty() ? 0 : 2) + (d.match_usb ? 1 : 0); }

}

ScreenClaims::ScreenClaims(const std::vector<DeviceConfig>& devices) {
    for (const auto& d : devices) rows_.push_back(Row{d, "", ""});
}

bool ScreenClaims::held(const std::string& sysname) const {
    return std::any_of(rows_.begin(), rows_.end(), [&](const Row& r) { return r.holds == sysname; });
}

void ScreenClaims::set_device(size_t device, const DeviceConfig& d) {
    std::lock_guard<std::mutex> lock(m_);
    if (rows_[device].config.match_text() != d.match_text()) rows_[device].port.clear();
    rows_[device].config = d;
}

void ScreenClaims::was_on(size_t device, const std::string& port) {
    std::lock_guard<std::mutex> lock(m_);
    rows_[device].port = port;
}

bool ScreenClaims::claim(size_t device, const NodeInfo& screen) {
    std::lock_guard<std::mutex> lock(m_);
    if (held(screen.sysname)) return false;
    rows_[device].holds = screen.sysname;
    rows_[device].port = screen.port();
    return true;
}

void ScreenClaims::release(size_t device) {
    std::lock_guard<std::mutex> lock(m_);
    rows_[device].holds.clear();
}

bool ScreenClaims::claimed(const std::string& sysname) {
    std::lock_guard<std::mutex> lock(m_);
    return held(sysname);
}

const NodeInfo* ScreenClaims::pick(size_t device, const std::vector<NodeInfo>& nodes) {
    std::lock_guard<std::mutex> lock(m_);
    std::vector<const NodeInfo*> free;
    for (const auto& n : nodes) {
        if (n.is_touchscreen() && !held(n.sysname)) free.push_back(&n);
    }
    std::sort(free.begin(), free.end(), [](const NodeInfo* a, const NodeInfo* b) { return port_order(*a, *b); });
    auto on_its_port = [&](size_t i) {
        return std::find_if(free.begin(), free.end(), [&](const NodeInfo* n) { return n->port() == rows_[i].port && matches(rows_[i].config, *n); });
    };
    std::vector<std::pair<std::pair<int, bool>, size_t>> waiting;
    for (size_t i = 0; i < rows_.size(); ++i) {
        if (rows_[i].holds.empty() || i == device) waiting.push_back({{says(rows_[i].config), on_its_port(i) != free.end()}, i});
    }
    std::stable_sort(waiting.begin(), waiting.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    for (const auto& [rank, i] : waiting) {
        auto screen = on_its_port(i);
        if (screen == free.end()) screen = std::find_if(free.begin(), free.end(), [&, i = i](const NodeInfo* n) { return matches(rows_[i].config, *n); });
        if (screen == free.end()) continue;
        if (i == device) return *screen;
        free.erase(screen);
    }
    return nullptr;
}

std::vector<int> ScreenClaims::matching(const std::vector<NodeInfo>& nodes) {
    std::lock_guard<std::mutex> lock(m_);
    std::vector<int> out;
    for (const auto& r : rows_)
        out.push_back(int(std::count_if(nodes.begin(), nodes.end(), [&](const NodeInfo& n) { return n.is_touchscreen() && matches(r.config, n); })));
    return out;
}

}
