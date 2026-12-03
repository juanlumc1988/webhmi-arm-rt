#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
# real-time workloads.
#
# Writes the seed corpus: corpus/<target>/<name>. It is what libFuzzer starts from and what the
# replay test runs, and it is committed, so this script is how it was made and how it is made again
# (python3 tests/fuzz/make_seeds.py). What a fuzzing run finds goes next to these by hand, named
# for what it was, not for its hash.
#
# The structured targets read their input with tests/fuzz/fuzz_input.h: a string is a length byte
# and then that many bytes.

import os

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "corpus")


def put(target, name, data):
    if isinstance(data, str):
        data = data.encode("latin-1")
    os.makedirs(os.path.join(ROOT, target), exist_ok=True)
    with open(os.path.join(ROOT, target, name), "wb") as f:
        f.write(data)


def S(text):
    """A string as Input::str reads it."""
    if isinstance(text, str):
        text = text.encode("latin-1")
    assert len(text) < 256
    return bytes([len(text)]) + text


# ---- decode -------------------------------------------------------------------------------
for i, text in enumerate([
        "/api/v1/items/a%20b", "a=1&b=%zz&c=+d&a=2", "%", "%4", "%00", "%c3%a9%C3%A9", "+", "",
        "k=v&k=w&=&&=x", "%25%32%35", "a%2Fb"]):
    put("decode", "seed%02d" % i, text)

# ---- router: a method byte (Get, Head, Post, Put, Delete, Options) and the path ----------
for i, (m, path) in enumerate([
        (0, "/api/v1/status"), (0, "/api/v1/items/42"), (2, "/api/v1/items/7/act"),
        (0, "/api/v1/items/%2F"), (0, "/api/v1/items/latest"), (3, "/api/v1/status"),
        (0, "/api/v1/%zz"), (0, "no-slash"), (0, "//"), (1, "/api/v1/items/a%20b"),
        (2, "/api/v1/items//act"), (4, "/api/v1/items/1")]):
    put("router", "seed%02d" % i, bytes([m]) + path.encode())

# ---- config: a profile byte (none, dedicated, shared, minimal, unknown) and the file -----
for i, (p, text) in enumerate([
        (0, "{}"), (1, '{"server":{"port":9000}}'), (2, '{"profile":"minimal"}'),
        (0, '{"auth":{"mode":"password","credentials_file":"/etc/webhmi/users"}}'),
        (0, '{"audit":{"path":"/var/log/webhmi/audit.log","requests":"all","keep":2}}'),
        (0, '{"server":{"listen":"0.0.0.0"}}'), (0, '{"thread":4}'), (0, '{"a":1,"a":2}'),
        (0, "["), (0, '{"server":{"threads":"4"}}'), (3, '{"telemetry":{"rate_hz":0}}'),
        (4, "{}"), (0, '{"server":{"allowed_hosts":["hmi.example","[::1]"]}}'),
        (0, '{"auth":{"allowed_origins":["https://hmi.example","http://x:99999"]}}'),
        (0, '{"resources":{"cpu_affinity":[0,1],"scheduler":"batch","nice":19}}'),
        (0, '{"$schema":"x","log":{"level":"debug"}}')]):
    put("config", "seed%02d" % i, bytes([p]) + text.encode())

# ---- ws_message: the text of a message from a client --------------------------------------
for i, text in enumerate([
        '{"v":1,"type":"ping","id":"a"}', '{"v":1,"type":"ping"}', '{"v":2,"type":"ping"}',
        '{"v":1,"type":"x"}', "[]", "{", '"\\ud800"', '{"v":1,"type":"ping","id":{"a":[1,2]}}',
        "", "null", '{"v":"1","type":"ping"}', '{"v":1,"type":"ping","id":"\\u00e9"}']):
    put("ws_message", "seed%02d" % i, text)
put("ws_message", "bad-utf8", b'{"v":1,"type":"ping","id":"\xff\xfe"}')
put("ws_message", "overlong", b'{"v":1,"type":"ping","id":"\xc0\xaf"}')

# ---- headers: 0 cookie | 1 X-Forwarded-For | 2 guard -------------------------------------
cookies = ["webhmi_session=abc", "a=b; webhmi_session=xyz; c=d", "webhmi_session=", "webhmi_session",
           "x=webhmi_session=1", "  webhmi_session = 1 ", "webhmi_session=a;webhmi_session=b", ";;;"]
for i, c in enumerate(cookies):
    put("headers", "cookie%02d" % i, bytes([0]) + S(c) + bytes([0]))
put("headers", "cookie-other-name", bytes([0]) + S("k=v; other=1") + bytes([1]) + S("other"))
for i, (peer, xff) in enumerate([
        (0, "198.51.100.9"), (0, "1.2.3.4, 198.51.100.9"), (1, "2001:db8::1"), (2, "198.51.100.9"),
        (0, ""), (0, "unknown"), (0, "1.2.3.4,"), (0, " 198.51.100.9 "), (3, "198.51.100.9"),
        (0, "999.1.1.1"), (4, "198.51.100.9")]):
    put("headers", "xff%02d" % i, bytes([1, peer]) + xff.encode())


def guard(method, which, host, origin, ctype, upgrade):
    out = bytes([2, method, which])
    for values in (host, origin, ctype, upgrade):
        out += bytes([len(values)]) + b"".join(S(v) for v in values)
    return out


put("headers", "guard-get-ok", guard(0, 0, ["hmi.example"], [], [], []))
put("headers", "guard-post-ok", guard(2, 1, ["hmi.example"], ["https://hmi.example"], ["application/json"], []))
put("headers", "guard-post-null-origin", guard(2, 1, ["hmi.example"], ["null"], ["application/json"], []))
put("headers", "guard-post-other-origin", guard(2, 1, ["hmi.example"], ["https://evil.example"], ["application/json"], []))
put("headers", "guard-two-hosts", guard(0, 0, ["hmi.example", "evil.example"], [], [], []))
put("headers", "guard-host-port", guard(0, 0, ["HMI.example:8080"], [], [], []))
put("headers", "guard-host-ipv6", guard(0, 0, ["[::1]:80"], [], [], []))
put("headers", "guard-ws-origin", guard(0, 0, ["hmi.example"], ["http://hmi.example"], [], ["websocket"]))
put("headers", "guard-ws-no-origin", guard(0, 0, ["hmi.example"], [], [], ["WebSocket, h2c"]))
put("headers", "guard-body-no-type", guard(2, 1, ["hmi.example"], [], [], []))
put("headers", "guard-body-charset", guard(2, 1, ["hmi.example"], [], ["application/json; charset=UTF-8"], []))
put("headers", "guard-body-text", guard(2, 1, ["hmi.example"], [], ["text/plain"], []))

# ---- credentials: a hash string, or a file ------------------------------------------------
hash_ok = "pbkdf2-sha256$100000$" + "A" * 22 + "$" + "A" * 43
for i, text in enumerate([
        hash_ok, "ana:" + hash_ok + ":operator\n", "ana:" + hash_ok + ":operator\nbob:" + hash_ok + ":viewer\n",
        "# a comment\n\nana:" + hash_ok + ":viewer", "ana:" + hash_ok + ":root\n", "ana:" + hash_ok + "\n",
        "ana:" + hash_ok + ":viewer\nana:" + hash_ok + ":viewer\n", "Ana:" + hash_ok + ":viewer\n",
        "pbkdf2-sha256$1$AA$AA", "pbkdf2-sha256$99999999999$" + "A" * 22 + "$" + "A" * 43,
        "pbkdf2-sha1$100000$" + "A" * 22 + "$" + "A" * 43, "", "\n\n", "ana::viewer", ":::"]):
    put("credentials", "seed%02d" % i, text)

# ---- login: the body of POST /api/v1/auth/login -------------------------------------------
for i, text in enumerate([
        '{"user":"ana","password":"pw"}', '{"user":"ana","password":"no"}', '{"user":"bob","password":"pw"}',
        "{}", "[", '{"user":1,"password":2}', '{"user":"ana"}', '{"user":"ana","password":"pw","x":1}',
        '{"user":"ana","user":"bob","password":"pw"}', '{"user":"ana","password":""}', "", "null",
        '{"user":"' + "a" * 2000 + '","password":"pw"}', '{"user":"ana","password":"pw\\u0000"}',
        '{"user":"ANA","password":"pw"}']):
    put("login", "seed%02d" % i, text)

# ---- command: the body of POST /api/v1/commands -------------------------------------------
for i, text in enumerate([
        '{"type":"nop"}', '{"type":"set_mode","argument":2}', '{"type":"reset_counters","argument":0}',
        '{"type":"set_mode","argument":4}', '{"type":"set_mode","argument":-1}', '{"type":"nop","argument":1}',
        '{"type":"set_mode","argument":9223372036854775807}', '{"type":"set_mode","argument":18446744073709551615}',
        '{"type":"set_mode","argument":1.0}', '{"type":"set_mode","argument":"1"}', '{"type":"reboot"}',
        '{"type":"set_mode","argument":1,"id":9}', '{"argument":1}', "{}", "[]", "null", "", "{",
        '{"type":"set_mode","argument":1,"argument":2}', '{"type":"nop"} x', '{"type":"' + "n" * 300 + '"}',
        '{"' + "k" * 40 + '":1,"type":"nop"}']):
    put("command", "seed%02d" % i, text)

# ---- chain: flags (1 session, 2 Host, 4 JSON), method, path, peer, query, headers, body ---
def chain(flags, method, path, peer=0, query="", headers=(), body=""):
    out = bytes([flags, method]) + S(path) + bytes([peer]) + S(query) + bytes([len(headers)])
    for name, value in headers:
        out += S(name) + S(value)
    return out + (body.encode() if isinstance(body, str) else body)


GET, HEAD, POST, PUT, PATCH, DELETE, OPTIONS = range(7)
login_ok = '{"user":"ana","password":"pw"}'
cases = {
    "health": chain(2, GET, "/api/v1/health"),
    "status-no-session": chain(2, GET, "/api/v1/status"),
    "status-session": chain(3, GET, "/api/v1/status"),
    "status-session-upper": chain(3, GET, "/API/V1/Status"),
    "status-encoded": chain(3, GET, "/api/v1/%73tatus"),
    "status-encoded-no-session": chain(2, GET, "/api/v1/%73tatus"),
    "health-encoded-no-session": chain(2, GET, "/api/v1/%68ealth"),
    "api-double-slash": chain(2, GET, "//api/v1/status"),
    "api-dot-segments": chain(2, GET, "/api/v1/../v1/status"),
    "api-bad-escape": chain(2, GET, "/api/%zz"),
    "login-ok": chain(6, POST, "/api/v1/auth/login", body=login_ok),
    "login-no-json-type": chain(2, POST, "/api/v1/auth/login", body=login_ok),
    "login-wrong-host": chain(4, POST, "/api/v1/auth/login", body=login_ok),
    "login-evil-origin": chain(6, POST, "/api/v1/auth/login", headers=[("Origin", "http://evil.example")], body=login_ok),
    "login-own-origin": chain(6, POST, "/api/v1/auth/login", headers=[("Origin", "http://localhost:8080")], body=login_ok),
    "logout-session": chain(7, POST, "/api/v1/auth/logout"),
    "logout-no-session": chain(6, POST, "/api/v1/auth/logout"),
    "session-session": chain(3, GET, "/api/v1/auth/session"),
    "telemetry-get": chain(3, GET, "/api/v1/telemetry", headers=[("Upgrade", "websocket"), ("Origin", "http://localhost:8080")]),
    "xff-from-loopback": chain(2, GET, "/api/v1/health", peer=0, headers=[("X-Forwarded-For", "198.51.100.9")]),
    "many-headers": chain(3, GET, "/api/v1/status", headers=[("X-%d" % i, "v") for i in range(5)]),
    "head-health": chain(2, HEAD, "/api/v1/health"),
    "options": chain(2, OPTIONS, "/api/v1/status"),
    "delete-status": chain(3, DELETE, "/api/v1/status"),
    "front-end-path": chain(2, GET, "/index.html"),
    "query": chain(3, GET, "/api/v1/status", query="a=1&b=%zz&a=2"),
    "api-encoded-first-segment": chain(2, GET, "/%61pi/v1/status"),
    "api-encoded-slash": chain(2, GET, "/api%2Fv1/status"),
    "api-upper-no-session": chain(2, GET, "/API/V1/STATUS"),
    "api-trailing-slash": chain(2, GET, "/api/v1/status/"),
    "api-bare": chain(2, GET, "/api"),
    "health-post": chain(2, POST, "/api/v1/health"),
    "health-with-query": chain(2, GET, "/api/v1/health", query="x=1"),
}
for name, data in cases.items():
    put("chain", name, data)

# ---- router, decode: a few the fuzzers found are added by hand below this line -----------
print("seeds written to", ROOT)
