// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/http/types.h"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace webhmi {
namespace http {

namespace {

char lower(char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

// The value of a hex digit, or -1.
int hex_value(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

std::optional<std::string_view> find_header(const Headers& headers, std::string_view name) {
    for (const auto& h : headers) {
        if (equals_ignore_case(h.first, name)) {
            return std::string_view(h.second);
        }
    }
    return std::nullopt;
}

}  // namespace

const char* to_string(Method method) {
    switch (method) {
    case Method::kGet:
        return "GET";
    case Method::kHead:
        return "HEAD";
    case Method::kPost:
        return "POST";
    case Method::kPut:
        return "PUT";
    case Method::kPatch:
        return "PATCH";
    case Method::kDelete:
        return "DELETE";
    case Method::kOptions:
        return "OPTIONS";
    }
    return "";
}

bool parse_method(std::string_view text, Method* out) {
    const Method all[] = {Method::kGet,   Method::kHead,   Method::kPost,   Method::kPut,
                          Method::kPatch, Method::kDelete, Method::kOptions};
    const auto* found  = std::find_if(std::begin(all), std::end(all),
                                      [&](Method m) { return text == to_string(m); });
    if (found == std::end(all)) {
        return false;
    }
    *out = *found;
    return true;
}

bool equals_ignore_case(std::string_view a, std::string_view b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(),
                      [](char x, char y) { return lower(x) == lower(y); });
}

std::optional<std::string_view> Request::header(std::string_view name) const {
    return find_header(headers, name);
}

std::optional<std::string_view> Response::header(std::string_view name) const {
    return find_header(headers, name);
}

void Response::set_header(std::string_view name, std::string_view value) {
    for (auto& h : headers) {
        if (equals_ignore_case(h.first, name)) {
            h.second = std::string(value);
            return;
        }
    }
    headers.emplace_back(std::string(name), std::string(value));
}

Response Response::json(int status, std::string body) {
    Response r;
    r.status = status;
    r.body   = std::move(body);
    r.set_header("Content-Type", "application/json");
    return r;
}

Response Response::error(int status, std::string_view code, std::string_view message) {
    std::string body = R"({"error":{"code":")";
    body += json_escape(code);
    body += R"(","message":")";
    body += json_escape(message);
    body += R"("}})";
    return json(status, std::move(body));
}

const char* reason_phrase(int status) {
    switch (status) {
    case 200:
        return "OK";
    case 201:
        return "Created";
    case 204:
        return "No Content";
    case 304:
        return "Not Modified";
    case 400:
        return "Bad Request";
    case 401:
        return "Unauthorized";
    case 403:
        return "Forbidden";
    case 404:
        return "Not Found";
    case 405:
        return "Method Not Allowed";
    case 408:
        return "Request Timeout";
    case 413:
        return "Payload Too Large";
    case 426:
        return "Upgrade Required";
    case 414:
        return "URI Too Long";
    case 429:
        return "Too Many Requests";
    case 431:
        return "Request Header Fields Too Large";
    case 500:
        return "Internal Server Error";
    case 501:
        return "Not Implemented";
    case 503:
        return "Service Unavailable";
    default:
        return "";
    }
}

bool percent_decode(std::string_view in, bool plus_as_space, std::string* out) {
    std::string result;
    result.reserve(in.size());
    for (std::size_t i = 0; i < in.size(); ++i) {
        const char c = in[i];
        if (c == '%') {
            // Two hex digits must follow, so index i + 2 must exist.
            if (i + 2 >= in.size()) {
                return false;
            }
            const int hi = hex_value(in[i + 1]);
            const int lo = hex_value(in[i + 2]);
            if (hi < 0 || lo < 0) {
                return false;
            }
            const char decoded = static_cast<char>(hi * 16 + lo);
            if (decoded == '\0') {
                return false;
            }
            result.push_back(decoded);
            i += 2;
        } else if (c == '+' && plus_as_space) {
            result.push_back(' ');
        } else {
            result.push_back(c);
        }
    }
    *out = std::move(result);
    return true;
}

bool parse_query(std::string_view in, std::map<std::string, std::string>* out) {
    std::map<std::string, std::string> result;
    std::size_t start = 0;
    while (start <= in.size()) {
        std::size_t end = in.find('&', start);
        if (end == std::string_view::npos) {
            end = in.size();
        }
        const std::string_view part = in.substr(start, end - start);
        if (!part.empty()) {
            const std::size_t eq = part.find('=');
            std::string key;
            std::string value;
            const bool ok =
                percent_decode(part.substr(0, eq), true, &key) &&
                (eq == std::string_view::npos || percent_decode(part.substr(eq + 1), true, &value));
            if (!ok) {
                return false;
            }
            result.emplace(std::move(key), std::move(value));  // emplace keeps the first
        }
        start = end + 1;
    }
    *out = std::move(result);
    return true;
}

std::string json_escape(std::string_view text) {
    static const char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(text.size() + 2);
    for (const char c : text) {
        const auto u = static_cast<unsigned char>(c);
        switch (c) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            if (u < 0x20) {
                out += "\\u00";
                out.push_back(kHex[u >> 4U]);
                out.push_back(kHex[u & 0xFU]);
            } else {
                out.push_back(c);
            }
        }
    }
    return out;
}

}  // namespace http
}  // namespace webhmi
