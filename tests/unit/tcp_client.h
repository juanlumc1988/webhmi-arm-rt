// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// Test support: a minimal HTTP client over a raw TCP socket. A client library
// would hide exactly what these tests need to control: the bytes on the wire,
// a request sent in pieces, a client that stops talking, one that hangs up.

#ifndef WEBHMI_TESTS_TCP_CLIENT_H
#define WEBHMI_TESTS_TCP_CLIENT_H

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>

#include "webhmi/http/types.h"

namespace webhmi {
namespace testing_support {

// One TCP connection to 127.0.0.1.
class TcpClient {
public:
    TcpClient() = default;
    ~TcpClient() { close(); }
    TcpClient(const TcpClient&)            = delete;
    TcpClient& operator=(const TcpClient&) = delete;

    // `receive_buffer_bytes` above 0 sets the size of the receive buffer before connecting: a
    // client that is slow to read is only one if its buffer, and the sender's, can fill.
    bool connect_to(std::uint16_t port, int receive_buffer_bytes = 0) {
        close();
        fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd_ < 0) {
            return false;
        }
        if (receive_buffer_bytes > 0) {
            ::setsockopt(fd_, SOL_SOCKET, SO_RCVBUF, &receive_buffer_bytes,
                         sizeof(receive_buffer_bytes));
        }
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port   = htons(port);
        ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
        if (::connect(fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
            close();
            return false;
        }
        return true;
    }

    // Sends all of `data`; false if the peer has gone.
    bool send_all(std::string_view data) const {
        std::size_t sent = 0;
        while (sent < data.size()) {
            const ssize_t n = ::send(fd_, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
            if (n <= 0) {
                return false;
            }
            sent += static_cast<std::size_t>(n);
        }
        return true;
    }

    // Reads until the peer closes the connection or `timeout_ms` passes with
    // nothing more arriving. `*closed` says which.
    std::string read_until_close(int timeout_ms, bool* closed = nullptr) {
        std::string out;
        char buffer[4096];
        for (;;) {
            pollfd p{fd_, POLLIN, 0};
            if (::poll(&p, 1, timeout_ms) <= 0) {
                if (closed != nullptr) {
                    *closed = false;
                }
                return out;
            }
            const ssize_t n = ::recv(fd_, buffer, sizeof(buffer), 0);
            if (n <= 0) {
                if (closed != nullptr) {
                    *closed = true;
                }
                return out;
            }
            out.append(buffer, static_cast<std::size_t>(n));
        }
    }

    // Waits up to `timeout_ms` for bytes and appends what arrives to `*out`. 1: some arrived; 0:
    // none within the time; -1: the peer has closed the connection, or it failed.
    int recv_some(std::string* out, int timeout_ms) {
        pollfd p{fd_, POLLIN, 0};
        const int ready = ::poll(&p, 1, timeout_ms);
        if (ready < 0) {
            return 0;  // a signal: the caller asks again
        }
        if (ready == 0) {
            return 0;
        }
        char buffer[4096];
        const ssize_t n = ::recv(fd_, buffer, sizeof(buffer), 0);
        if (n <= 0) {
            return -1;
        }
        out->append(buffer, static_cast<std::size_t>(n));
        return 1;
    }

    // True if the peer closes the connection within `timeout_ms`; any bytes it
    // sends first are read and dropped.
    bool peer_closes_within(int timeout_ms) {
        bool closed = false;
        read_until_close(timeout_ms, &closed);
        return closed;
    }

    void close() {
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
    }

private:
    int fd_ = -1;
};

struct HttpResult {
    bool parsed = false;
    int status  = 0;
    http::Headers headers;
    std::string body;
    std::string raw;

    std::string header(std::string_view name) const {
        for (const auto& h : headers) {
            if (http::equals_ignore_case(h.first, name)) {
                return h.second;
            }
        }
        return "<absent>";
    }
};

// Parses an HTTP/1.1 response that carries Content-Length (or no body).
inline HttpResult parse_response(const std::string& raw) {
    HttpResult r;
    r.raw                      = raw;
    const std::size_t head_end = raw.find("\r\n\r\n");
    if (head_end == std::string::npos || raw.compare(0, 5, "HTTP/") != 0) {
        return r;
    }
    const std::size_t first_space = raw.find(' ');
    if (first_space == std::string::npos) {
        return r;
    }
    r.status = static_cast<int>(std::strtol(raw.c_str() + first_space + 1, nullptr, 10));

    std::size_t line = raw.find("\r\n") + 2;
    while (line < head_end + 2) {
        const std::size_t end   = raw.find("\r\n", line);
        const std::string text  = raw.substr(line, end - line);
        const std::size_t colon = text.find(':');
        if (colon != std::string::npos) {
            std::size_t v = colon + 1;
            while (v < text.size() && text[v] == ' ') {
                ++v;
            }
            r.headers.emplace_back(text.substr(0, colon), text.substr(v));
        }
        line = end + 2;
    }
    r.body   = raw.substr(head_end + 4);
    r.parsed = r.status != 0;
    return r;
}

// One request on its own connection, which the server closes after answering.
inline HttpResult http_exchange(std::uint16_t port, const std::string& method,
                                const std::string& target, const std::string& extra_headers = "",
                                const std::string& body = "", int timeout_ms = 3000) {
    TcpClient client;
    if (!client.connect_to(port)) {
        return {};
    }
    std::string request =
        method + " " + target + " HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n";
    request += extra_headers;
    if (!body.empty() || method == "POST" || method == "PUT") {
        request += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    }
    request += "\r\n" + body;
    if (!client.send_all(request)) {
        return {};
    }
    return parse_response(client.read_until_close(timeout_ms));
}

}  // namespace testing_support
}  // namespace webhmi

#endif  // WEBHMI_TESTS_TCP_CLIENT_H
