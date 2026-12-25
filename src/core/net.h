#pragma once

#include "core/fd.h"

#include <cstdint>
#include <netinet/in.h>
#include <optional>
#include <string>
#include <vector>

namespace tto {

struct Address {
    std::string ip;
    uint16_t port = 0;

    std::string text() const { return ip + ":" + std::to_string(port); }
    bool operator==(const Address& o) const { return port == o.port && ip == o.ip; }
    bool operator!=(const Address& o) const { return !(*this == o); }
};

bool valid_ip(const std::string& s);
std::optional<Address> parse_address(const std::string& s);
sockaddr_in to_sockaddr(const Address& a);
Address address_of(const sockaddr_in& a);

UniqueFd sending_socket();

std::vector<std::string> own_ips();
bool sends_to_itself(const Address& listen, const Address& to);
// The two may overlap, as an address and 0.0.0.0 on one port do, so a plain attempt to bind would run into our own socket.
std::string listen_problem_after(const Address& held, const Address& to);

}
