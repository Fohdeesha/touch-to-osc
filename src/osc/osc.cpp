#include "osc/osc.h"

#include "core/text.h"

#include <cstring>
#include <optional>

namespace tto::osc {

namespace {

constexpr int kMaxDepth = 4;
const char kBundleTag[8] = {'#', 'b', 'u', 'n', 'd', 'l', 'e', 0};

template <typename To, typename From>
To bits(From v) {
    static_assert(sizeof(To) == sizeof(From));
    To out;
    std::memcpy(&out, &v, sizeof out);
    return out;
}

void put_padded(std::vector<uint8_t>& out, const std::string& s) {
    out.insert(out.end(), s.begin(), s.end());
    out.push_back(0);
    while (out.size() % 4) out.push_back(0);
}

void put_be32(std::vector<uint8_t>& out, uint32_t v) {
    for (int shift : {24, 16, 8, 0}) out.push_back(uint8_t(v >> shift));
}

void put_be64(std::vector<uint8_t>& out, uint64_t v) {
    put_be32(out, uint32_t(v >> 32));
    put_be32(out, uint32_t(v));
}

struct Encoder {
    std::vector<uint8_t>& out;
    void operator()(int32_t v) const { put_be32(out, uint32_t(v)); }
    void operator()(float v) const { put_be32(out, bits<uint32_t>(v)); }
    void operator()(int64_t v) const { put_be64(out, uint64_t(v)); }
    void operator()(double v) const { put_be64(out, bits<uint64_t>(v)); }
    void operator()(const std::string& v) const { put_padded(out, v); }
};

struct Reader {
    const uint8_t* data;
    size_t len;
    size_t pos = 0;

    bool at_end() const { return pos == len; }

    bool text(std::string& out) {
        size_t start = pos;
        while (pos < len && data[pos] != 0) ++pos;
        if (pos >= len) return false;
        out.assign(reinterpret_cast<const char*>(data + start), pos - start);
        ++pos;
        while (pos % 4) {
            if (pos >= len || data[pos] != 0) return false;
            ++pos;
        }
        return true;
    }

    bool be32(uint32_t& v) {
        if (pos > len || len - pos < 4) return false;
        v = 0;
        for (int i = 0; i < 4; ++i) v = (v << 8) | data[pos++];
        return true;
    }

    bool be64(uint64_t& v) {
        uint32_t hi, lo;
        if (!be32(hi) || !be32(lo)) return false;
        v = (uint64_t(hi) << 32) | lo;
        return true;
    }
};

const char* unsupported_type(char t) {
    switch (t) {
    case 'b': return "a blob (b)";
    case 'm': return "a MIDI message (m)";
    case 'c': return "a character (c)";
    case 'r': return "a colour (r)";
    case 't': return "a time tag (t)";
    case 'S': return "a symbol (S)";
    case 'N': return "nil (N)";
    case 'I': return "an impulse (I)";
    case '[':
    case ']': return "an array ([ ])";
    default: return "of a type OSC does not have";
    }
}

std::optional<Arg> read_arg(Reader& r, char type) {
    uint32_t v32;
    uint64_t v64;
    std::string s;
    switch (type) {
    case 'i':
        if (r.be32(v32)) return Arg(int32_t(v32));
        break;
    case 'f':
        if (r.be32(v32)) return Arg(bits<float>(v32));
        break;
    case 'h':
        if (r.be64(v64)) return Arg(int64_t(v64));
        break;
    case 'd':
        if (r.be64(v64)) return Arg(bits<double>(v64));
        break;
    case 's':
        if (r.text(s)) return Arg(std::move(s));
        break;
    case 'T': return Arg(int32_t(1));
    case 'F': return Arg(int32_t(0));
    }
    return std::nullopt;
}

bool is_supported(char t) { return t && std::strchr("ifhdsTF", t); }

std::string read_message(const uint8_t* data, size_t len, Message& m) {
    const std::string cut = "the message is cut short or not OSC";
    Reader r{data, len};
    if (len < 4 || len % 4 || !r.text(m.address) || printable(m.address) != m.address) {
        m.address.clear();
        return cut;
    }
    if (std::string p = address_problem(m.address); !p.empty()) return p;
    // older senders leave the type tags out when there are no arguments
    if (r.at_end()) return {};
    if (data[r.pos] != ',') return "it has arguments and no type tags";
    std::string tags;
    if (!r.text(tags)) return cut;
    if (tags.size() - 1 > kMaxArgs) return "it has " + std::to_string(tags.size() - 1) + " arguments: at most " + std::to_string(kMaxArgs) + " are read";
    for (size_t i = 1; i < tags.size(); ++i) {
        const std::string which = "argument " + std::to_string(i);
        if (!is_supported(tags[i])) return which + " is " + unsupported_type(tags[i]) + ": commands take numbers (i, h, f, d, T, F) and text (s)";
        std::optional<Arg> a = read_arg(r, tags[i]);
        if (!a) return cut;
        if (const std::string* s = std::get_if<std::string>(&*a); s && s->size() > kMaxText)
            return which + " is " + std::to_string(s->size()) + " characters long: at most " + std::to_string(kMaxText) + " are read";
        m.args.push_back(std::move(*a));
    }
    return r.at_end() ? std::string() : cut;
}

void read_packet(const uint8_t* data, size_t len, int depth, Packet& out) {
    auto unreadable = [&](const char* why) { out.unreadable.push_back({Message(), why}); };
    if (len < 16 || std::memcmp(data, kBundleTag, sizeof kBundleTag) != 0) {
        Message m;
        std::string why = read_message(data, len, m);
        if (why.empty()) out.messages.push_back(std::move(m));
        else out.unreadable.push_back({std::move(m), std::move(why)});
        return;
    }
    if (depth >= kMaxDepth) return unreadable("a bundle is nested too deep");
    Reader r{data, len, 16};
    while (!r.at_end()) {
        uint32_t size;
        if (!r.be32(size) || size == 0 || size % 4 || size > len - r.pos) return unreadable("a bundle is cut short");
        read_packet(data + r.pos, size, depth + 1, out);
        r.pos += size;
    }
}

}

std::string address_problem(const std::string& a) {
    const std::string must = "an address is a slash, then printable characters without spaces, # or a comma, at most 512 of them";
    if (a.empty() || a[0] != '/' || a.size() > 512 || printable(a) != a || a.find_first_of(" #") != std::string::npos) return must;
    if (a.find_first_of("*?[]{}") != std::string::npos) return "address patterns (* ? [ ] { }) are not supported: send one message for each address";
    return a.find(',') == std::string::npos ? std::string() : must;
}

std::vector<uint8_t> encode(const Message& m) {
    // in the order of Arg's types
    static const char kTags[] = "ifshd";
    static_assert(sizeof kTags - 1 == std::variant_size_v<Arg>);
    std::vector<uint8_t> out;
    put_padded(out, m.address);
    std::string tags = ",";
    for (const auto& a : m.args) tags += kTags[a.index()];
    put_padded(out, tags);
    for (const auto& a : m.args) std::visit(Encoder{out}, a);
    return out;
}

std::vector<uint8_t> encode_bundle(const std::vector<Message>& msgs) {
    std::vector<uint8_t> out(kBundleTag, kBundleTag + sizeof kBundleTag);
    put_be64(out, 1);
    for (const auto& m : msgs) {
        auto bytes = encode(m);
        put_be32(out, uint32_t(bytes.size()));
        out.insert(out.end(), bytes.begin(), bytes.end());
    }
    return out;
}

Packet decode(const uint8_t* data, size_t len) {
    Packet out;
    read_packet(data, len, 0, out);
    return out;
}

void Writer::put(const void* p, size_t n) {
    if (!ok_ || cap_ - pos_ < n) {
        ok_ = false;
        return;
    }
    std::memcpy(buf_ + pos_, p, n);
    pos_ += n;
}

void Writer::padded(const char* str) {
    static const uint8_t zeros[4] = {0, 0, 0, 0};
    size_t n = std::strlen(str);
    put(str, n);
    put(zeros, 4 - (n % 4));
}

void Writer::be32(uint32_t v) {
    uint8_t b[4] = {uint8_t(v >> 24), uint8_t(v >> 16), uint8_t(v >> 8), uint8_t(v)};
    put(b, 4);
}

void Writer::begin_bundle() {
    pos_ = 0;
    ok_ = true;
    put(kBundleTag, sizeof kBundleTag);
    h(1);
}

void Writer::begin_message(const char* address, const char* tags) {
    size_at_ = pos_;
    be32(0);
    padded(address);
    static const uint8_t zeros[4] = {0, 0, 0, 0};
    size_t n = std::strlen(tags);
    put(",", 1);
    put(tags, n);
    put(zeros, 4 - ((n + 1) % 4));
}

void Writer::f(float v) { be32(bits<uint32_t>(v)); }

void Writer::h(int64_t v) {
    be32(uint32_t(uint64_t(v) >> 32));
    be32(uint32_t(uint64_t(v)));
}

void Writer::end_message() {
    if (!ok_) return;
    uint32_t size = uint32_t(pos_ - size_at_ - 4);
    uint8_t b[4] = {uint8_t(size >> 24), uint8_t(size >> 16), uint8_t(size >> 8), uint8_t(size)};
    std::memcpy(buf_ + size_at_, b, 4);
}

}
