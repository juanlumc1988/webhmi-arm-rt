// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// Test support: a WebSocket client at the level of the bytes (RFC 6455), over TcpClient. A client
// library would hide what these tests control: the status of a refused upgrade, a message sent in
// the wrong way, a Close that is or is not answered, and a client that stops reading.
//
// It behaves as a browser does where that matters: it masks what it sends, answers a ping with a
// pong and a Close with a Close.

#ifndef WEBHMI_TESTS_WS_CLIENT_H
#define WEBHMI_TESTS_WS_CLIENT_H

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "tcp_client.h"

namespace webhmi {
namespace testing_support {

class WsRawClient {
public:
    struct Frame {
        int opcode = 0;  // 0x1 text, 0x2 binary, 0x8 close, 0x9 ping, 0xA pong
        bool fin   = true;
        std::string payload;
    };

    TcpClient& tcp() { return tcp_; }

    // Connects, asks for the upgrade of `path`, and reads the answer's head. True only if the
    // answer is 101; `*status` is the status either way (0 if there was no answer), and `*head` the
    // head. Bytes that arrived after the head are kept for read_frame().
    bool open(std::uint16_t port, const std::string& path, int* status = nullptr,
              std::string* head = nullptr, const std::string& extra_headers = "",
              int receive_buffer_bytes = 0) {
        buffer_.clear();
        got_close_ = false;
        if (status != nullptr) {
            *status = 0;
        }
        if (!tcp_.connect_to(port, receive_buffer_bytes)) {
            return false;
        }
        const std::string request =
            "GET " + path + " HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(port) +
            "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
            "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n" +
            extra_headers + "\r\n";
        if (!tcp_.send_all(request)) {
            return false;
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        std::size_t end     = std::string::npos;
        while ((end = buffer_.find("\r\n\r\n")) == std::string::npos) {
            if (std::chrono::steady_clock::now() > deadline || tcp_.recv_some(&buffer_, 100) < 0) {
                break;
            }
        }
        if (end == std::string::npos) {
            return false;
        }
        const std::string answer = buffer_.substr(0, end + 4);
        buffer_.erase(0, end + 4);
        if (head != nullptr) {
            *head = answer;
        }
        const std::size_t space = answer.find(' ');
        const int code =
            space == std::string::npos
                ? 0
                : static_cast<int>(std::strtol(answer.c_str() + space + 1, nullptr, 10));
        if (status != nullptr) {
            *status = code;
        }
        return code == 101;
    }

    bool send_text(std::string_view text) { return send_frame(0x1, true, text); }

    bool send_frame(std::uint8_t opcode, bool fin, std::string_view payload) {
        std::string frame;
        frame.push_back(static_cast<char>((fin ? 0x80 : 0x00) | opcode));
        if (payload.size() < 126) {
            frame.push_back(static_cast<char>(0x80 | payload.size()));
        } else if (payload.size() < 65536) {
            frame.push_back(static_cast<char>(0x80 | 126));
            frame.push_back(static_cast<char>(payload.size() >> 8));
            frame.push_back(static_cast<char>(payload.size() & 0xFF));
        } else {
            frame.push_back(static_cast<char>(0x80 | 127));
            for (int shift = 56; shift >= 0; shift -= 8) {
                frame.push_back(static_cast<char>(
                    (static_cast<std::uint64_t>(payload.size()) >> shift) & 0xFF));
            }
        }
        const char mask[4] = {0x11, 0x22, 0x33, 0x44};
        frame.append(mask, 4);
        for (std::size_t i = 0; i < payload.size(); ++i) {
            frame.push_back(static_cast<char>(payload[i] ^ mask[i % 4]));
        }
        return tcp_.send_all(frame);
    }

    // A Close with a code and a reason, as a browser sends one.
    bool send_close(std::uint16_t code, std::string_view reason = "") {
        std::string payload;
        payload.push_back(static_cast<char>(code >> 8));
        payload.push_back(static_cast<char>(code & 0xFF));
        payload.append(reason.data(), reason.size());
        return send_frame(0x8, true, payload);
    }

    // The next frame, waiting up to `timeout_ms`. False if none came in the time, or the peer has
    // closed the connection (`eof()` says which).
    bool read_frame(Frame* out, int timeout_ms) {
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        for (;;) {
            if (parse(out)) {
                return true;
            }
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                                  deadline - std::chrono::steady_clock::now())
                                  .count();
            if (left <= 0) {
                return false;
            }
            const int got = tcp_.recv_some(&buffer_, static_cast<int>(left));
            if (got < 0) {
                eof_ = true;
                return parse(out);
            }
        }
    }

    // The next text message, answering a ping on the way and a Close with a Close, as a browser
    // does. False if none came: then `got_close()` says whether the server ended the connection.
    bool read_text(std::string* out, int timeout_ms) {
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        for (;;) {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                                  deadline - std::chrono::steady_clock::now())
                                  .count();
            if (left <= 0) {
                return false;
            }
            Frame frame;
            if (!read_frame(&frame, static_cast<int>(left))) {
                return false;
            }
            switch (frame.opcode) {
            case 0x1:
                *out = frame.payload;
                return true;
            case 0x9:
                send_frame(0xA, true, frame.payload);
                break;
            case 0x8:
                note_close(frame.payload);
                send_frame(0x8, true, frame.payload);  // the reply a browser gives
                return false;
            default:
                break;
            }
        }
    }

    // Reads until the server's Close has come (answering it), or the connection has ended, or the
    // time has passed. True if a Close was seen: `close_code()` and `close_reason()` are then its.
    bool wait_for_close(int timeout_ms) {
        std::string ignored;
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        while (!got_close_ && std::chrono::steady_clock::now() < deadline && !eof_) {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                                  deadline - std::chrono::steady_clock::now())
                                  .count();
            read_text(&ignored, static_cast<int>(left > 0 ? left : 1));
        }
        return got_close_;
    }

    bool got_close() const { return got_close_; }
    std::uint16_t close_code() const { return close_code_; }
    const std::string& close_reason() const { return close_reason_; }
    bool eof() const { return eof_; }

private:
    bool parse(Frame* out) {
        if (buffer_.size() < 2) {
            return false;
        }
        const auto byte = [&](std::size_t i) { return static_cast<unsigned char>(buffer_[i]); };
        std::uint64_t length = byte(1) & 0x7FU;
        std::size_t at       = 2;
        if (length == 126) {
            if (buffer_.size() < 4) {
                return false;
            }
            length = (static_cast<std::uint64_t>(byte(2)) << 8U) | byte(3);
            at     = 4;
        } else if (length == 127) {
            if (buffer_.size() < 10) {
                return false;
            }
            length = 0;
            for (std::size_t i = 2; i < 10; ++i) {
                length = (length << 8U) | byte(i);
            }
            at = 10;
        }
        const bool masked         = (byte(1) & 0x80U) != 0;  // a server does not mask
        const std::size_t mask_at = at;
        if (masked) {
            at += 4;
        }
        if (buffer_.size() < at + length) {
            return false;
        }
        out->opcode  = byte(0) & 0x0F;
        out->fin     = (byte(0) & 0x80U) != 0;
        out->payload = buffer_.substr(at, static_cast<std::size_t>(length));
        if (masked) {
            for (std::size_t i = 0; i < out->payload.size(); ++i) {
                out->payload[i] = static_cast<char>(out->payload[i] ^ buffer_[mask_at + i % 4]);
            }
        }
        buffer_.erase(0, at + static_cast<std::size_t>(length));
        return true;
    }

    void note_close(const std::string& payload) {
        got_close_ = true;
        if (payload.size() >= 2) {
            close_code_ =
                static_cast<std::uint16_t>((static_cast<unsigned char>(payload[0]) << 8U) |
                                           static_cast<unsigned char>(payload[1]));
            close_reason_ = payload.substr(2);
        } else {
            close_code_ = 1005;
            close_reason_.clear();
        }
    }

    TcpClient tcp_;
    std::string buffer_;
    bool got_close_           = false;
    bool eof_                 = false;
    std::uint16_t close_code_ = 0;
    std::string close_reason_;
};

}  // namespace testing_support
}  // namespace webhmi

#endif  // WEBHMI_TESTS_WS_CLIENT_H
