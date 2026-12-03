// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// Whose request it is, behind a proxy (docs/adr/0008, section 5). The TCP peer of a request that
// came through the proxy on the same machine is the loopback for all of them, and the throttle of
// the logins and the audit would take every client for one. With the setting on, and only when the
// peer is the loopback, the address of the client is the LAST entry of `X-Forwarded-For`: the one
// that the proxy we trust appended. The first can be written by the client. An entry that is not
// an IP literal is not believed, and the peer's address stays.
//
// This is the outermost step of the chain, so that every other step, the audit included, sees the
// address of the client.
#ifndef WEBHMI_HTTP_FORWARDED_H
#define WEBHMI_HTTP_FORWARDED_H

#include <optional>
#include <string>
#include <string_view>

#include "webhmi/http/middleware.h"
#include "webhmi/http/types.h"

namespace webhmi {
namespace http {

// The client's address that `request` says, or nothing if it does not say one that can be
// believed (the peer is not the loopback, or there is no usable entry).
std::optional<std::string> forwarded_client(const Request& request);

// Replaces `remote_address` by `forwarded_client()` where there is one.
Middleware resolve_client_address();

}  // namespace http
}  // namespace webhmi

#endif  // WEBHMI_HTTP_FORWARDED_H
