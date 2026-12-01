// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/http/static_site.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "webhmi/http/router.h"
#include "webhmi/http/types.h"

namespace webhmi {
namespace http {

namespace {

struct MimeType {
    const char* extension;  // lower case, no dot
    const char* type;
};

// Text types carry their charset: the front end is UTF-8, and a browser that is
// left to guess may guess wrong.
constexpr MimeType kMimeTypes[] = {
    {"html", "text/html; charset=utf-8"},
    {"htm", "text/html; charset=utf-8"},
    {"css", "text/css; charset=utf-8"},
    {"js", "text/javascript; charset=utf-8"},
    {"mjs", "text/javascript; charset=utf-8"},
    {"json", "application/json; charset=utf-8"},
    {"map", "application/json; charset=utf-8"},
    {"webmanifest", "application/manifest+json; charset=utf-8"},
    {"txt", "text/plain; charset=utf-8"},
    {"xml", "application/xml; charset=utf-8"},
    {"svg", "image/svg+xml"},
    {"png", "image/png"},
    {"jpg", "image/jpeg"},
    {"jpeg", "image/jpeg"},
    {"gif", "image/gif"},
    {"webp", "image/webp"},
    {"avif", "image/avif"},
    {"ico", "image/x-icon"},
    {"woff", "font/woff"},
    {"woff2", "font/woff2"},
    {"ttf", "font/ttf"},
    {"otf", "font/otf"},
    {"wasm", "application/wasm"},
    {"gz", "application/gzip"},
};

constexpr const char* kUnknownType = "application/octet-stream";

std::string lowered(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return out;
}

std::string_view trimmed(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) {
        s.remove_suffix(1);
    }
    return s;
}

// The type of the file at `path`, from the extension of its last segment.
std::string type_of(const std::string& path) {
    const std::size_t slash = path.rfind('/');
    const std::string name  = path.substr(slash + 1);
    const std::size_t dot   = name.rfind('.');
    if (dot == std::string::npos || dot + 1 == name.size()) {
        return kUnknownType;
    }
    const std::string extension = lowered(std::string_view(name).substr(dot + 1));
    for (const MimeType& m : kMimeTypes) {
        if (extension == m.extension) {
            return m.type;
        }
    }
    return kUnknownType;
}

// A hash of the bytes, as the opaque part of an ETag. FNV-1a, 64 bits: it only
// has to tell two versions of one URL apart, nobody gains by making two files
// collide (the files are the deployer's), and a hash of the bytes -- unlike the
// modification time -- is the same on every board a release is copied to.
std::string etag_of(const std::string& data, const char* suffix) {
    std::uint64_t hash = 14695981039346656037ULL;
    for (const char c : data) {
        hash ^= static_cast<unsigned char>(c);
        hash *= 1099511628211ULL;
    }
    static const char kHex[] = "0123456789abcdef";
    std::string out          = "\"";
    for (int shift = 60; shift >= 0; shift -= 4) {
        out.push_back(kHex[(hash >> static_cast<unsigned>(shift)) & 0xFU]);
    }
    out += suffix;
    out += '"';
    return out;
}

bool is_gzip_data(const std::string& data) {
    return data.size() >= 2 && static_cast<unsigned char>(data[0]) == 0x1F &&
           static_cast<unsigned char>(data[1]) == 0x8B;
}

// A quality value is 0 or 1, with an optional fraction ("0.5", "1.000"). True
// if it is valid and above zero.
bool positive_quality(std::string_view q) {
    q = trimmed(q);
    if (q.empty() || (q[0] != '0' && q[0] != '1')) {
        return false;
    }
    bool positive = q[0] == '1';
    if (q.size() == 1) {
        return positive;
    }
    if (q[1] != '.') {
        return false;
    }
    for (std::size_t i = 2; i < q.size(); ++i) {
        if (q[i] < '0' || q[i] > '9') {
            return false;
        }
        if (q[i] != '0') {
            positive = true;
        }
    }
    return positive;
}

// Whether an Accept-Encoding header allows gzip: "gzip" (or, failing that, "*")
// with a quality above zero. Anything that cannot be understood is a no, which
// is the safe answer: the identity form is always right.
bool accepts_gzip(std::optional<std::string_view> header) {
    if (!header.has_value()) {
        return false;
    }
    std::optional<bool> gzip;
    std::optional<bool> any;
    std::string_view rest = *header;
    while (!rest.empty()) {
        const std::size_t comma     = rest.find(',');
        const std::string_view item = trimmed(rest.substr(0, comma));
        rest = comma == std::string_view::npos ? std::string_view() : rest.substr(comma + 1);

        const std::size_t semicolon = item.find(';');
        const std::string coding    = lowered(trimmed(item.substr(0, semicolon)));
        bool allowed                = true;
        if (semicolon != std::string_view::npos) {
            const std::string_view param = trimmed(item.substr(semicolon + 1));
            if (param.size() >= 2 && (param[0] == 'q' || param[0] == 'Q') && param[1] == '=') {
                allowed = positive_quality(param.substr(2));
            } else {
                allowed = false;  // a parameter that is not understood
            }
        }
        if (coding == "gzip") {
            gzip = allowed;
        } else if (coding == "*") {
            any = allowed;
        }
    }
    return gzip.has_value() ? *gzip : any.value_or(false);
}

// Whether an If-None-Match header names `etag` (or is "*"). The comparison is
// the weak one, as it is for If-None-Match on GET and HEAD: a "W/" prefix is
// ignored. A header that does not parse matches nothing, so the file is sent.
bool names_etag(std::optional<std::string_view> header, const std::string& etag) {
    if (!header.has_value()) {
        return false;
    }
    std::string_view rest = trimmed(*header);
    if (rest == "*") {
        return true;
    }
    while (!rest.empty()) {
        rest = trimmed(rest);
        if (rest.empty()) {
            break;
        }
        if (rest.front() == ',') {
            rest.remove_prefix(1);
            continue;
        }
        if (rest.substr(0, 2) == "W/") {
            rest.remove_prefix(2);
        }
        if (rest.empty() || rest.front() != '"') {
            return false;
        }
        const std::size_t close = rest.find('"', 1);
        if (close == std::string_view::npos) {
            return false;
        }
        const std::string_view tag = rest.substr(0, close + 1);
        rest                       = trimmed(rest.substr(close + 1));
        // After a tag comes a comma or the end; anything else is not a list of
        // tags, and a header that is not understood names nothing.
        if (!rest.empty() && rest.front() != ',') {
            return false;
        }
        if (tag == etag) {
            return true;
        }
    }
    return false;
}

Response not_found() {
    return Response::error(404, "not_found", "no such resource");
}

}  // namespace

StaticSite::StaticSite(StaticOptions options) : options_(std::move(options)) {}

bool StaticSite::valid_path(const std::string& path) {
    if (path.size() < 2 || path.front() != '/' || path.back() == '/') {
        return false;
    }
    for (const char c : path) {
        const auto u = static_cast<unsigned char>(c);
        if (u < 0x20 || u == 0x7F || c == '\\') {
            return false;
        }
    }
    std::size_t start = 1;
    for (;;) {
        const std::size_t end = path.find('/', start);
        const std::string segment =
            path.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (segment.empty() || segment == "." || segment == "..") {
            return false;
        }
        if (end == std::string::npos) {
            return true;
        }
        start = end + 1;
    }
}

bool StaticSite::add(const std::string& path, std::string content, std::string gzip,
                     std::string* error) {
    const auto fail = [&](const std::string& why) {
        if (error != nullptr) {
            *error = why;
        }
        return false;
    };
    if (!valid_path(path)) {
        return fail("'" + path + "' cannot be the path of a served file");
    }
    if (files_.count(path) != 0) {
        return fail("'" + path + "' is already there");
    }
    if (!gzip.empty() && !is_gzip_data(gzip)) {
        return fail("the gzip form of '" + path + "' does not begin like gzip data");
    }
    Entry entry;
    entry.type = type_of(path);
    entry.etag = etag_of(content, "");
    if (!gzip.empty() && gzip.size() < content.size()) {
        entry.gzip_etag = etag_of(gzip, "-gz");
        entry.gzip      = std::move(gzip);
    }
    bytes_ += content.size() + entry.gzip.size();
    entry.content = std::move(content);
    files_.emplace(path, std::move(entry));
    return true;
}

Response StaticSite::serve(const Request& request) const {
    std::string path;
    if (request.path.empty() || request.path.front() != '/' ||
        !percent_decode(request.path, false, &path)) {
        return Response::error(400, "bad_request", "the path is not correctly percent-encoded");
    }
    if (path.back() == '/') {
        path += options_.index;
    }
    const auto found = files_.find(path);
    if (found == files_.end()) {
        return not_found();
    }
    if (request.method != Method::kGet && request.method != Method::kHead) {
        Response r = Response::error(405, "method_not_allowed",
                                     "this resource does not support that method");
        r.set_header("Allow", "GET, HEAD");
        return r;
    }

    const Entry& entry      = found->second;
    const bool has_gzip     = !entry.gzip.empty();
    const bool gzip         = has_gzip && accepts_gzip(request.header("Accept-Encoding"));
    const std::string& etag = gzip ? entry.gzip_etag : entry.etag;

    Response r;
    r.set_header("ETag", etag);
    if (!options_.cache_control.empty()) {
        r.set_header("Cache-Control", options_.cache_control);
    }
    if (has_gzip) {
        // Whichever form this response is: a cache must not hand the one to a
        // client that asked for the other.
        r.set_header("Vary", "Accept-Encoding");
    }
    if (names_etag(request.header("If-None-Match"), etag)) {
        r.status = 304;
        return r;
    }

    r.set_header("Content-Type", entry.type);
    r.set_header("X-Content-Type-Options", "nosniff");
    const std::string& body = gzip ? entry.gzip : entry.content;
    if (gzip) {
        r.set_header("Content-Encoding", "gzip");
    }
    if (request.method == Method::kHead) {
        r.set_header("Content-Length", std::to_string(body.size()));
    } else {
        r.body = body;
    }
    return r;
}

Handler StaticSite::handler() const {
    return [this](const Request& request) { return serve(request); };
}

}  // namespace http
}  // namespace webhmi
