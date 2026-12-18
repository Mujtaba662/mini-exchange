#include "exchange/net.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace exch::net {

void die(const std::string& what) {
    std::fprintf(stderr, "error: %s: %s\n", what.c_str(), std::strerror(errno));
    std::exit(1);
}

void set_nonblocking(int fd) {
    const int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) die("fcntl O_NONBLOCK");
}

void set_nodelay(int fd) {
    int one = 1;
    if (setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one) < 0) die("setsockopt TCP_NODELAY");
}

void set_rcvbuf(int fd, int bytes) {
    // Best effort: the kernel caps this at net.core.rmem_max.
    setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &bytes, sizeof bytes);
}

sockaddr_in make_addr(const std::string& host, std::uint16_t port) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    if (inet_pton(AF_INET, host.c_str(), &a.sin_addr) != 1) {
        std::fprintf(stderr, "error: '%s' is not an IPv4 address\n", host.c_str());
        std::exit(1);
    }
    return a;
}

int tcp_listen(std::uint16_t port) {
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) die("socket");
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    const sockaddr_in a = make_addr("0.0.0.0", port);
    if (bind(fd, reinterpret_cast<const sockaddr*>(&a), sizeof a) < 0) die("bind TCP port " + std::to_string(port));
    if (listen(fd, 64) < 0) die("listen");
    set_nonblocking(fd);
    return fd;
}

int tcp_connect(const std::string& host, std::uint16_t port) {
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) die("socket");
    const sockaddr_in a = make_addr(host, port);
    if (connect(fd, reinterpret_cast<const sockaddr*>(&a), sizeof a) < 0) {
        die("connect to " + host + ":" + std::to_string(port) + " (is exchange_server running?)");
    }
    set_nodelay(fd);
    set_nonblocking(fd);
    return fd;
}

int udp_socket(std::uint16_t bind_port) {
    const int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) die("socket UDP");
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    const sockaddr_in a = make_addr("0.0.0.0", bind_port);
    if (bind(fd, reinterpret_cast<const sockaddr*>(&a), sizeof a) < 0) die("bind UDP port " + std::to_string(bind_port));
    set_nonblocking(fd);
    return fd;
}

long send_some(int fd, const char* data, std::size_t len) {
    std::size_t done = 0;
    while (done < len) {
        const ssize_t n = ::send(fd, data + done, len - done, MSG_NOSIGNAL);
        if (n > 0) {
            done += static_cast<std::size_t>(n);
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            break;  // socket buffer full; caller keeps the rest for later
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            return -1;
        }
    }
    return static_cast<long>(done);
}

}  // namespace exch::net
