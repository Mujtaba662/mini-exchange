#pragma once
// Small POSIX socket helpers (Linux). Each one exits with a clear message on failure,
// since these programs can't do anything useful without their sockets.
#include <netinet/in.h>

#include <cstdint>
#include <string>

namespace exch::net {

[[noreturn]] void die(const std::string& what);  // prints what + strerror(errno), exits

void set_nonblocking(int fd);
void set_nodelay(int fd);          // turn off Nagle: send small messages immediately
void set_rcvbuf(int fd, int bytes);

sockaddr_in make_addr(const std::string& host, std::uint16_t port);

int tcp_listen(std::uint16_t port);                            // non-blocking listener
int tcp_connect(const std::string& host, std::uint16_t port);  // blocking connect, then non-blocking
int udp_socket(std::uint16_t bind_port);                       // non-blocking; 0 = any port

// Writes as much of [data, data+len) as the socket takes right now.
// Returns bytes written, or -1 if the connection is broken.
long send_some(int fd, const char* data, std::size_t len);

}  // namespace exch::net
