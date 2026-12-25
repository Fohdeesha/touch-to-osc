#include "core/net.h"

#include "core/process.h"
#include "core/text.h"

#include <arpa/inet.h>
#include <cstring>
#include <net/if.h>
#include <sys/ioctl.h>
#include <sys/socket.h>

namespace tto {

namespace {

std::string bind_problem(const Address& a) {
    UniqueFd fd(socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0));
    const sockaddr_in to = to_sockaddr(a);
    return fd && bind(fd.get(), reinterpret_cast<const sockaddr*>(&to), sizeof to) == 0 ? std::string() : errno_str();
}

}

UniqueFd sending_socket() { return needed(socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0), "a UDP socket"); }

// not with getifaddrs: that opens a netlink socket, which the service's sandbox does not let it do
std::vector<std::string> own_ips() {
    std::vector<std::string> out;
    UniqueFd fd(socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0));
    ifreq all[128];
    ifconf c{};
    c.ifc_len = int(sizeof all);
    c.ifc_req = all;
    if (!fd || ioctl(fd.get(), SIOCGIFCONF, &c) != 0) return out;
    for (size_t i = 0; i < size_t(c.ifc_len) / sizeof(ifreq); ++i) {
        sockaddr_in a{};
        std::memcpy(&a, &all[i].ifr_addr, sizeof a);
        if (a.sin_family == AF_INET) out.push_back(address_of(a).ip);
    }
    return out;
}

bool valid_ip(const std::string& s) {
    in_addr a{};
    return s.find('\0') == std::string::npos && inet_pton(AF_INET, s.c_str(), &a) == 1;
}

std::optional<Address> parse_address(const std::string& s) {
    size_t colon = s.rfind(':');
    if (colon == std::string::npos) return std::nullopt;
    std::string ip = s.substr(0, colon), port = s.substr(colon + 1);
    if (!valid_ip(ip) || port.empty() || port.size() > 5 || port.find_first_not_of("0123456789") != std::string::npos) return std::nullopt;
    int n = std::stoi(port);
    if (n < 1 || n > 65535) return std::nullopt;
    return Address{ip, uint16_t(n)};
}

sockaddr_in to_sockaddr(const Address& a) {
    sockaddr_in out{};
    out.sin_family = AF_INET;
    out.sin_port = htons(a.port);
    inet_pton(AF_INET, a.ip.c_str(), &out.sin_addr);
    return out;
}

Address address_of(const sockaddr_in& a) {
    char ip[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &a.sin_addr, ip, sizeof ip);
    return Address{ip, ntohs(a.sin_port)};
}

bool sends_to_itself(const Address& listen, const Address& to) {
    if (to.port != listen.port) return false;
    return to.ip == listen.ip || (listen.ip == "0.0.0.0" && (starts_with(to.ip, "127.") || has(own_ips(), to.ip)));
}

std::string listen_problem_after(const Address& held, const Address& to) {
    if (to == held) return {};
    if (to.port != held.port) return bind_problem(to);
    // all of this port is ours already: only whether the address is this machine's is left to ask
    if (held.ip == "0.0.0.0") return bind_problem(Address{to.ip, 0});
    if (to.ip != "0.0.0.0") return bind_problem(to);
    for (const std::string& ip : own_ips()) {
        if (ip == held.ip) continue;
        if (std::string p = bind_problem(Address{ip, to.port}); !p.empty()) return p + ", at " + ip;
    }
    return {};
}

}
