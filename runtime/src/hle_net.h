#pragma once

#include <cstdint>
#include <string>

namespace nx::net {

// This port never contacts a service: the console is always offline, and the compiler drops every path that opens a
// host connection.
constexpr bool online_enabled() { return false; }

// Returns the original Nintendo hostname last resolved to this IPv4 address (network byte order),
// so TLS SNI can still be sent when the game connects by resolved IP.
std::string lookup_sni_host(uint32_t ipv4_be);

// Returns the underlying native socket descriptor (SOCKET on Windows, int fd on POSIX) for a virtual nn::socket fd.
intptr_t get_host_socket(int fd);

}  // namespace nx::net
