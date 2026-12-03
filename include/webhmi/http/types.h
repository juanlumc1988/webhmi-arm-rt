// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The vocabulary the application speaks to its HTTP server in: a request, a
// response, and the small text utilities both need. None of it depends on any
// HTTP library, which is what lets the server behind it be replaced (the spike
// of E5 compares several) and the whole application be tested without a socket.

#ifndef WEBHMI_HTTP_TYPES_H
#define WEBHMI_HTTP_TYPES_H

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "webhmi/security/role.h"

namespace webhmi {
namespace http {

enum class Method { kGet, kHead, kPost, kPut, kPatch, kDelete, kOptions };

const char* to_string(Method method);

// Case-sensitive, as the HTTP method token is. False for anything that is not
// one of the methods above.
bool parse_method(std::string_view text, Method* out);

using Headers = std::vector<std::pair<std::string, std::string>>;

// Header names compare without regard to case.
bool equals_ignore_case(std::string_view a, std::string_view b);

// Who is asking, as the authentication step found out. Only that step writes it, and it writes
// it over whatever was there: no request arrives with one.
struct Identity {
    bool authenticated = false;                       // a session; false is anonymous
    std::string user;                                 // empty if anonymous
    security::Role role   = security::Role::kViewer;  // what the request may do
    std::uint64_t session = 0;                        // the session's id; 0 if there is none
};

// What the steps of the chain learn about a request that the step that keeps the record of it
// (docs/adr/0008, audit) needs, though it is outside them and sees a request they have copied. The
// copies of a request share one: the audit step makes it, the others write into it.
struct RequestNote {
    std::string user;           // who it was, if a session was found or made
    std::uint64_t session = 0;  // and which
};

struct Request {
    Method method = Method::kGet;
    std::string path;                          // as received, percent-encoded, no query
    std::map<std::string, std::string> query;  // decoded; the first of a repeated key wins
    Headers headers;
    std::string body;
    std::string remote_address;
    std::map<std::string, std::string> params;  // filled by the router from {name} segments
    Identity identity;                          // filled by the authentication step
    std::shared_ptr<RequestNote> note;          // null unless the audit step made one

    // The first header of this name, if any.
    std::optional<std::string_view> header(std::string_view name) const;
};

struct Response {
    int status = 200;
    Headers headers;
    std::string body;

    // Sets a header, replacing any of the same name.
    void set_header(std::string_view name, std::string_view value);

    std::optional<std::string_view> header(std::string_view name) const;

    // A response with a JSON body, already serialised.
    static Response json(int status, std::string body);

    // The error body every failure in this API uses:
    //   {"error":{"code":"not_found","message":"..."}}
    static Response error(int status, std::string_view code, std::string_view message);
};

// The standard reason phrase for a status code ("Not Found"), or "" if unknown.
const char* reason_phrase(int status);

// Decodes %XX sequences. With `plus_as_space`, '+' becomes a space (form and
// query encoding; not for paths). False if a % is not followed by two hex
// digits, or if the result would contain a NUL byte, which no path or
// parameter may.
bool percent_decode(std::string_view in, bool plus_as_space, std::string* out);

// Parses "a=1&b=two%20words" into decoded key/value pairs. A key with no '='
// has an empty value. False if any part is malformed. The first of a repeated
// key is kept.
bool parse_query(std::string_view in, std::map<std::string, std::string>* out);

// Escapes a string for use inside a JSON string literal: quotes, backslash and
// control characters. Bytes of 0x80 and above are passed through, so valid
// UTF-8 stays valid UTF-8.
std::string json_escape(std::string_view text);

}  // namespace http
}  // namespace webhmi

#endif  // WEBHMI_HTTP_TYPES_H
