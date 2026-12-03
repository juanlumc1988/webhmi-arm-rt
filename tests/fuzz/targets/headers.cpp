// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// What a client writes in its headers and that the daemon reads before anyone is known: the
// Cookie, X-Forwarded-For (the client's address behind a proxy) and Host, Origin and Content-Type
// (what stops another site from using the device through a browser).

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "fuzz_input.h"
#include "webhmi/http/cookie.h"
#include "webhmi/http/forwarded.h"
#include "webhmi/http/guard.h"
#include "webhmi/http/middleware.h"
#include "webhmi/http/types.h"
#include "webhmi/net/address.h"

namespace {

using namespace webhmi::http;  // NOLINT(google-build-using-namespace)

std::string lower(std::string text) {
    for (char& c : text) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return text;
}

void cookie(const std::string& header, const std::string& name) {
    const auto value = find_cookie(header, name);
    if (value) {
        // What is found is a piece of the header, and is one value: not a list.
        FUZZ_CHECK(value->data() >= header.data());
        FUZZ_CHECK(value->data() + value->size() <= header.data() + header.size());
        FUZZ_CHECK(value->find(';') == std::string_view::npos);
    }
}

void forwarded(const std::string& peer, const std::string& header) {
    Request request;
    request.remote_address = peer;
    request.headers.emplace_back("X-Forwarded-For", header);
    const auto client = forwarded_client(request);
    if (client) {
        // Only a proxy on this machine is believed, and what it says is an address.
        FUZZ_CHECK(webhmi::net::is_loopback_ip(peer));
        FUZZ_CHECK(webhmi::net::is_ip_literal(*client));
    }
    const Response r = resolve_client_address()(request, [&](const Request& seen) {
        FUZZ_CHECK(seen.remote_address == (client ? *client : peer));
        return Response();
    });
    FUZZ_CHECK(r.status == 200);
}

void guard(webhmi::fuzz::Input* in) {
    static const Method kMethods[] = {Method::kGet, Method::kHead, Method::kPost, Method::kPut,
                                      Method::kDelete};
    GuardConfig config;
    config.allowed_hosts               = {"hmi.example"};
    config.allowed_origins             = {"https://hmi.example"};
    static const Middleware middleware = guard_requests(config);

    Request request;
    request.method           = kMethods[in->byte() % (sizeof(kMethods) / sizeof(kMethods[0]))];
    const std::uint8_t which = in->byte();
    // Each header is given or not, once or twice, so that what a client repeats is tried too.
    for (const char* name : {"Host", "Origin", "Content-Type", "Upgrade"}) {
        const auto times = static_cast<std::uint8_t>(in->byte() % 3);
        for (std::uint8_t i = 0; i < times; ++i) {
            request.headers.emplace_back(name, in->str(80));
        }
    }
    if ((which & 1U) != 0U) {
        request.body = "{}";
    }

    const Response r = middleware(request, [](const Request&) { return Response(); });
    FUZZ_CHECK(r.status == 200 || r.status == 403 || r.status == 415);
    if (r.status != 200) {
        return;
    }
    // Let through: one Host, which names this server and nothing else.
    std::size_t hosts = 0;
    for (const auto& h : request.headers) {
        hosts += equals_ignore_case(h.first, "Host") ? 1U : 0U;
    }
    FUZZ_CHECK(hosts == 1);
    const auto host_header = request.header("Host");
    FUZZ_CHECK(host_header.has_value());
    const std::string host = lower(std::string(*host_header));
    FUZZ_CHECK(host.compare(0, 11, "hmi.example") == 0);
    FUZZ_CHECK(host.size() == 11 || host[11] == ':');
    // And what could change something came from this site or one that is allowed.
    const bool reads  = request.method == Method::kGet || request.method == Method::kHead;
    const auto origin = request.header("Origin");
    if (!reads && origin) {
        const std::string text = lower(std::string(*origin));
        FUZZ_CHECK(text != "null");
        FUZZ_CHECK(text == "https://hmi.example" || text == "http://" + host ||
                   text == "https://" + host);
    }
    if (!request.body.empty()) {
        FUZZ_CHECK(request.header("Content-Type").has_value());
    }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    webhmi::fuzz::Input in(data, size);
    switch (in.byte() % 3) {
    case 0:
        cookie(in.str(120), in.byte() % 2 == 0 ? "webhmi_session" : in.str(16));
        break;
    case 1: {
        static const char* const kPeers[] = {"127.0.0.1", "::1", "10.0.0.1", "::ffff:127.0.0.1",
                                             "localhost"};
        const std::string peer            = kPeers[in.byte() % 5];
        forwarded(peer, in.rest());
        break;
    }
    default:
        guard(&in);
        break;
    }
    return 0;
}
