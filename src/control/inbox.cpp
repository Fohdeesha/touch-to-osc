#include "control/inbox.h"

#include "control/wire.h"
#include "core/log.h"
#include "core/text.h"

#include <climits>
#include <sys/socket.h>
#include <utility>

namespace tto {

namespace {

constexpr size_t kLargestPacket = 65536;
constexpr int kMaxPackets = 64;
constexpr Nanos kLongestTurn = 300 * kMs;
constexpr Nanos kEchoMemory = 5 * kSec;
constexpr size_t kMaxEchoing = 256;

std::string left_out(Budget& b) {
    const uint64_t n = b.take_skipped();
    return n ? " (" + std::to_string(n) + " more like this were left out of the log)" : std::string();
}

std::optional<int32_t> seq_of(const osc::Message& request) {
    const auto n = request.args.empty() ? std::nullopt : whole_number(request.args[0]);
    return n && *n >= INT32_MIN && *n <= INT32_MAX ? std::optional<int32_t>(int32_t(*n)) : std::nullopt;
}

std::optional<Address> named_by(const osc::Message& subscribe, const Address& from) {
    const auto port = subscribe.args.empty() ? std::nullopt : whole_number(subscribe.args[0]);
    if (!port || *port < 1 || *port > 65535 || *port == from.port) return std::nullopt;
    return Address{from.ip, uint16_t(*port)};
}

}

Inbox::Inbox(UniqueFd port, const SettingsStore& settings, Receivers& receivers, Commands& commands, std::string prefix)
    : port_(std::move(port)), settings_(settings), receivers_(receivers), commands_(commands), prefix_(std::move(prefix)), buffer_(kLargestPacket) {}

bool Inbox::take_packets() {
    const Nanos began = monotonic_ns();
    bool any = false;
    Nanos now = began;
    for (int n = 0; n < kMaxPackets && now - began < kLongestTurn; ++n, now = monotonic_ns()) {
        sockaddr_in sender{};
        socklen_t len = sizeof sender;
        const ssize_t got = recvfrom(port_.get(), buffer_.data(), buffer_.size(), 0, reinterpret_cast<sockaddr*>(&sender), &len);
        if (got < 0) break;
        const Address from = address_of(sender);
        const osc::Packet p = osc::decode(buffer_.data(), size_t(got));
        if (!settings_.now().allows(from.ip)) {
            take_from_outsider(p, from, now);
            continue;
        }
        any = true;
        take(p, from, now);
    }
    return any;
}

void Inbox::take(const osc::Packet& p, const Address& from, Nanos now) {
    for (const auto& m : p.messages) take_message(m, from, now);
    for (const auto& u : p.unreadable) take_unreadable(u, from, now);
}

void Inbox::take_message(const osc::Message& m, const Address& from, Nanos now) {
    if (came_from_here(m.address)) return note_echo(from, m.address, now);
    if (log::min_level() >= log::Level::debug && debug_log_.take(now))
        TTO_DEBUG("OSC %s from %s%s", m.address.c_str(), from.text().c_str(), left_out(debug_log_).c_str());
    if (m.address == address("request")) return take_request(m, from, now);
    // the status it was sent comes back too, and each part of it would set what it reports, perhaps over a newer change
    if (sends_echoes(from, now) && !commands_.only_asks(m.address)) return;
    const Commands::Outcome o = commands_.run(m, from, now);
    if (o.later) waiting_ = Waiting{from, m.address, std::nullopt, {}};
    else if (!o.ok) refuse(from, m, o.note, now);
}

void Inbox::take_unreadable(const osc::Unreadable& u, const Address& from, Nanos now) {
    const osc::Message& m = u.read;
    if (m.address.empty()) {
        if (unreadable_log_.take(now))
            TTO_WARN("something from %s could not be read as OSC (%s)%s", from.text().c_str(), u.why.c_str(), left_out(unreadable_log_).c_str());
        return;
    }
    if (came_from_here(m.address)) return note_echo(from, m.address, now);
    const auto seq = m.address == address("request") ? seq_of(m) : std::nullopt;
    if (!seq) return refuse(from, m, u.why, now);
    log_refusal(m.address, from, u.why, now);
    reply(from, *seq, false, u.why);
}

void Inbox::take_request(const osc::Message& m, const Address& from, Nanos now) {
    const auto seq = seq_of(m);
    const std::string* inner = m.args.size() < 2 ? nullptr : std::get_if<std::string>(&m.args[1]);
    if (!seq || !inner) return refuse(from, m, "a request needs a seq number, an address, then the command's arguments", now);
    const osc::Message command{*inner, {m.args.begin() + 2, m.args.end()}};
    const std::vector<uint8_t> bytes = osc::encode(command);
    const std::string used = "seq " + std::to_string(*seq) + " was used for another command in the last " + std::to_string(kKeepReplies / kSec) +
                             " s: use a new seq for each command";
    if (waiting_ && waiting_->seq == seq && waiting_->from == from) {
        if (waiting_->command != bytes) reply(from, *seq, false, used);
        return;
    }
    KeptReplies::Reply kept;
    switch (kept_.find(from, *seq, bytes, now, &kept)) {
    case KeptReplies::Lookup::repeat: return reply(from, *seq, kept.ok, kept.note);
    case KeptReplies::Lookup::conflict: return reply(from, *seq, false, used);
    case KeptReplies::Lookup::none: break;
    }
    Commands::Outcome o;
    if (std::string p = osc::address_problem(*inner); !p.empty()) o = {false, "the command in a request needs an OSC address: " + p};
    else if (*inner == address("request")) o = {false, "a request cannot carry another request"};
    else o = commands_.run(command, from, now);
    if (o.later) {
        waiting_ = Waiting{from, *inner, seq, bytes};
        return;
    }
    if (!o.ok) {
        log_refusal(*inner, from, o.note, now);
        const auto named = *inner == address("subscribe") ? named_by(command, from) : std::nullopt;
        if (named) receivers_.answer_only(*named, packet({address("error"), {*inner, o.note}}));
    }
    kept_.keep(from, *seq, bytes, {o.ok, o.note}, now);
    reply(from, *seq, o.ok, o.note);
}

void Inbox::restart_checked(const Commands::Outcome& o, Nanos now) {
    if (!waiting_) return;
    const Waiting w = std::move(*waiting_);
    waiting_.reset();
    if (!w.seq) {
        if (!o.ok) refuse(w.from, {w.address, {}}, o.note, now);
        return;
    }
    if (!o.ok) log_refusal(w.address, w.from, o.note, now);
    if (o.ok) restart_request_ = CarryOver::Request{w.from, *w.seq, w.command, o.note};
    kept_.keep(w.from, *w.seq, w.command, {o.ok, o.note}, now);
    reply(w.from, *w.seq, o.ok, o.note);
}

void Inbox::keep_answer(const CarryOver::Request& r, Nanos now) { kept_.keep(r.from, r.seq, r.command, {true, r.note}, now); }

void Inbox::reply(const Address& to, int32_t seq, bool ok, const std::string& note) {
    receivers_.answer(to, {address("reply"), {seq, std::string(ok ? "ok" : "refused"), note}});
}

void Inbox::refuse(const Address& from, const osc::Message& m, const std::string& why, Nanos now) {
    log_refusal(m.address, from, why, now);
    const osc::Message error{address("error"), {m.address, why}};
    receivers_.answer(from, error);
    const auto named = m.address == address("subscribe") ? named_by(m, from) : std::nullopt;
    if (named && !receivers_.leases().find(*named)) receivers_.answer_only(*named, packet(error));
}

void Inbox::log_refusal(const std::string& at, const Address& from, const std::string& why, Nanos now) {
    if (refused_log_.take(now)) TTO_WARN("OSC %s from %s refused: %s%s", printable(at).c_str(), from.ip.c_str(), why.c_str(), left_out(refused_log_).c_str());
}

std::string Inbox::outsider_reason(const std::string& ip) const {
    if (has(settings_.overrides().allowed_removed, ip))
        return ip + " may not send commands here: it was taken off the allowed hosts over OSC (a saved setting); send " + address("allowed_ips/add") + " " +
               ip + " from an allowed host, or " + address("settings/forget") + " allowed_ips";
    return ip + " may not send commands here: add it to osc.allowed_ips in " + settings_.config_path() + " and restart touch-to-osc, or send " +
           address("allowed_ips/add") + " " + ip + " from an allowed host";
}

void Inbox::take_from_outsider(const osc::Packet& p, const Address& from, Nanos now) {
    auto answer_allowed = [&] {
        if (outsider_answers_.take(now)) return true;
        ++unanswered_;
        return false;
    };
    const osc::Message *first = nullptr, *subscribe = nullptr;
    auto look_at = [&](const osc::Message& m) {
        if (m.address.empty()) return;
        if (came_from_here(m.address)) return note_echo(from, m.address, now);
        if (m.address == address("hello")) {
            const auto named = named_by(m, from);
            if (answer_allowed()) receivers_.answer_only(named && named->port > 1 ? *named : from, packet(commands_.here(false)));
            return;
        }
        if (m.address == address("subscribe")) subscribe = subscribe ? subscribe : &m;
        else first = first ? first : &m;
    };
    for (const auto& m : p.messages) look_at(m);
    for (const auto& u : p.unreadable) look_at(u.read);
    // its own allowance for a subscribe: whoever tries to connect finds out why it does not, whatever else its machine sends
    for (const auto& [m, host] : {std::pair{subscribe, &outsiders_subscribing_}, std::pair{first, &outsiders_}}) {
        if (!m || !host->take(from.ip, now) || !answer_allowed()) continue;
        const std::string why = outsider_reason(from.ip);
        if (outsider_log_.take(now))
            TTO_WARN("OSC %s from %s refused: %s%s", m->address.c_str(), from.ip.c_str(), why.c_str(), left_out(outsider_log_).c_str());
        const Bytes error = packet({address("error"), {m->address, why}});
        receivers_.answer_only(from, error);
        const auto named = m == subscribe ? named_by(*m, from) : std::nullopt;
        if (named) receivers_.answer_only(*named, error);
    }
}

bool Inbox::came_from_here(const std::string& at) const { return starts_with(at, prefix_ + "/") && is_only_sent(at.substr(prefix_.size() + 1)); }

void Inbox::note_echo(const Address& from, const std::string& at, Nanos now) {
    if (echoes_.size() < kMaxEchoing || echoes_.count(from.text())) echoes_[from.text()] = now;
    if (echo_log_.take(now))
        TTO_WARN(
            "%s sends what only touch-to-osc sends (%s), so something there passes on or sends back what it gets: turn that off, or its feedback. It gets no "
            "answer, and settings from it count only inside %s/request while it goes on%s",
            from.text().c_str(), at.c_str(), prefix_.c_str(), left_out(echo_log_).c_str());
}

bool Inbox::sends_echoes(const Address& from, Nanos now) const {
    const auto e = echoes_.find(from.text());
    return e != echoes_.end() && now - e->second < kEchoMemory;
}

void Inbox::tick(Nanos now) {
    for (auto it = echoes_.begin(); it != echoes_.end();) it = now - it->second < kEchoMemory ? std::next(it) : echoes_.erase(it);
    if (!unanswered_ || !unanswered_log_.take(now)) return;
    TTO_WARN("%llu messages from hosts outside osc.allowed_ips were not answered (too many)", (unsigned long long)unanswered_);
    unanswered_ = 0;
}

}
