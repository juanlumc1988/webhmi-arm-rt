// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include "webhmi/http/router.h"

#include <algorithm>
#include <cstddef>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "webhmi/http/types.h"

namespace webhmi {
namespace http {

namespace {

// Splits "/a/b/c" into {"a", "b", "c"}. The root "/" has no segments at all.
// Empty segments elsewhere are kept, so "/a//b" and "/a/" yield an empty segment
// that no pattern matches.
std::vector<std::string> split_path(std::string_view path) {
    std::vector<std::string> segments;
    if (path == "/") {
        return segments;
    }
    std::size_t start = 1;  // after the leading '/'
    for (;;) {
        const std::size_t end = path.find('/', start);
        if (end == std::string_view::npos) {
            segments.emplace_back(path.substr(start));
            return segments;
        }
        segments.emplace_back(path.substr(start, end - start));
        start = end + 1;
    }
}

bool is_parameter(const std::string& segment) {
    return segment.size() >= 2 && segment.front() == '{' && segment.back() == '}';
}

std::string parameter_name(const std::string& segment) {
    return segment.substr(1, segment.size() - 2);
}

// A pattern segment is valid if it is plain text, or exactly "{name}".
bool valid_segment(const std::string& segment) {
    const bool has_brace = segment.find_first_of("{}") != std::string::npos;
    if (!has_brace) {
        return !segment.empty();
    }
    if (!is_parameter(segment)) {
        return false;
    }
    const std::string name = parameter_name(segment);
    return !name.empty() && name.find_first_of("{}") == std::string::npos;
}

// The Allow header value: the methods registered for the path, with HEAD where
// GET is, in a fixed order.
std::string allow_value(const std::set<Method>& methods) {
    std::set<Method> all = methods;
    if (all.count(Method::kGet) != 0) {
        all.insert(Method::kHead);
    }
    std::string out;
    for (const Method m : all) {
        if (!out.empty()) {
            out += ", ";
        }
        out += to_string(m);
    }
    return out;
}

// How specific a match is: the number of literal segments. Used to prefer
// "/items/new" over "/items/{id}".
std::size_t literal_count(const std::vector<std::string>& segments) {
    return static_cast<std::size_t>(std::count_if(
        segments.begin(), segments.end(), [](const std::string& s) { return !is_parameter(s); }));
}

// Runs a handler; a failure of it is the one 500 of this API, and `*failed` says
// that it was one. The text of an exception is not sent: it may say more about
// the machine than a client should be told.
Response run_handler(const Handler& handler, const Request& request, bool* failed) {
    *failed = false;
    try {
        return handler(request);
    } catch (...) {
        *failed = true;
        return Response::error(500, "internal_error", "the request could not be processed");
    }
}

}  // namespace

bool Router::add(Method method, const std::string& pattern, Handler handler) {
    if (pattern.empty() || pattern.front() != '/' || !handler) {
        return false;
    }
    std::vector<std::string> segments = split_path(pattern);
    std::set<std::string> names;
    for (const std::string& s : segments) {
        if (!valid_segment(s)) {
            return false;
        }
        if (is_parameter(s) && !names.insert(parameter_name(s)).second) {
            return false;
        }
    }
    for (const Route& r : routes_) {
        if (r.method == method && r.pattern == pattern) {
            return false;
        }
    }
    routes_.push_back(Route{method, pattern, std::move(segments), std::move(handler)});
    return true;
}

bool Router::matches(const Route& route, const std::vector<std::string>& segments,
                     std::map<std::string, std::string>* params) {
    if (route.segments.size() != segments.size()) {
        return false;
    }
    std::map<std::string, std::string> found;
    for (std::size_t i = 0; i < segments.size(); ++i) {
        const std::string& pattern = route.segments[i];
        if (is_parameter(pattern)) {
            if (segments[i].empty()) {
                return false;
            }
            std::string decoded;
            if (!percent_decode(segments[i], false, &decoded)) {
                return false;
            }
            found[parameter_name(pattern)] = std::move(decoded);
        } else if (pattern != segments[i]) {
            return false;
        }
    }
    *params = std::move(found);
    return true;
}

std::vector<std::pair<Method, std::string>> Router::routes() const {
    std::vector<std::pair<Method, std::string>> out;
    out.reserve(routes_.size());
    for (const Route& r : routes_) {
        out.emplace_back(r.method, r.pattern);
    }
    return out;
}

void Router::set_fallback(Handler handler) {
    fallback_ = std::move(handler);
}

Response Router::dispatch(Request request) const {
    if (request.path.empty() || request.path.front() != '/') {
        return Response::error(400, "bad_request", "the path must begin with '/'");
    }
    // Reject bad encoding up front, so a handler never sees a path it cannot
    // trust. The segments stay encoded: "%2F" in a parameter must not split it.
    std::string decoded_path;
    if (!percent_decode(request.path, false, &decoded_path)) {
        return Response::error(400, "bad_request", "the path is not correctly percent-encoded");
    }
    const std::vector<std::string> segments = split_path(request.path);

    const bool head     = request.method == Method::kHead;
    const Method wanted = head ? Method::kGet : request.method;

    const Route* best = nullptr;
    std::map<std::string, std::string> best_params;
    std::set<Method> methods_for_path;
    for (const Route& route : routes_) {
        std::map<std::string, std::string> params;
        if (!matches(route, segments, &params)) {
            continue;
        }
        methods_for_path.insert(route.method);
        if (route.method == wanted &&
            (best == nullptr || literal_count(route.segments) > literal_count(best->segments))) {
            best        = &route;
            best_params = std::move(params);
        }
    }

    if (best == nullptr) {
        if (methods_for_path.empty()) {
            if (fallback_) {
                bool failed = false;
                return run_handler(fallback_, request, &failed);
            }
            return Response::error(404, "not_found", "no such resource");
        }
        Response r = Response::error(405, "method_not_allowed",
                                     "this resource does not support that method");
        r.set_header("Allow", allow_value(methods_for_path));
        return r;
    }

    request.params    = std::move(best_params);
    bool failed       = false;
    Response response = run_handler(best->handler, request, &failed);
    if (failed) {
        return response;
    }

    if (head) {
        // The body the GET would have sent is not sent, but the length is.
        response.set_header("Content-Length", std::to_string(response.body.size()));
        response.body.clear();
    }
    return response;
}

}  // namespace http
}  // namespace webhmi
