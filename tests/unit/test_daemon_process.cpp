// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// webhmid as a program, started the way a user or systemd starts it: its command
// line, what it prints, how it reacts to signals, its exit status, and, with the
// RT simulator running as a process of its own, the whole path from the real-time
// side to an HTTP client.

#include <netinet/in.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <nlohmann/json.hpp>  // IWYU pragma: keep
#include <nlohmann/json_fwd.hpp>

#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "child_process.h"
#include "sanitized.h"  // IWYU pragma: keep
#include "tcp_client.h"
#include "temp_tree.h"
#include "webhmi/bridge/clock.h"
#include "webhmi/core/version.h"
#include "ws_client.h"
#include "ws_schema.h"

using nlohmann::json;
using webhmi::testing_support::ChildProcess;
using webhmi::testing_support::command_for;
using webhmi::testing_support::http_exchange;
using webhmi::testing_support::telemetry_problems;
using webhmi::testing_support::TempTree;
using webhmi::testing_support::WsRawClient;

namespace {

// Slow enough for a program under an emulator to start and to stop.
constexpr int kStartMs = 30000;
constexpr int kStopMs  = 15000;

std::string unique_region() {
    static int counter = 0;
    return "/webhmi-proc-" + std::to_string(::getpid()) + "-" + std::to_string(counter++);
}

std::vector<std::string> daemon_command(const std::vector<std::string>& arguments) {
    return command_for(WEBHMI_EMULATOR, WEBHMI_DAEMON_PATH, arguments);
}

std::vector<std::string> sim_command(const std::vector<std::string>& arguments) {
    return command_for(WEBHMI_EMULATOR, WEBHMI_RT_SIM_PATH, arguments);
}

// The port a started daemon says it listens on, or 0.
std::uint16_t port_of(ChildProcess* daemon) {
    std::string line;
    if (!daemon->wait_for_stdout("listening on", kStartMs, &line)) {
        return 0;
    }
    const std::size_t colon = line.rfind(':');
    return colon == std::string::npos
               ? 0
               : static_cast<std::uint16_t>(std::stoi(line.substr(colon + 1)));
}

// Runs the daemon with `arguments` until it exits; its exit status, or -1.
int run_to_exit(const std::vector<std::string>& arguments, std::string* out, std::string* err) {
    ChildProcess child;
    if (!child.start(daemon_command(arguments))) {
        return -1;
    }
    int code = -1;
    if (!child.wait_exit(kStartMs, &code)) {
        return -1;
    }
    *out = child.stdout_text();
    *err = child.stderr_text();
    return code;
}

// What the system says of each thread of a process: its niceness and its scheduling policy
// (SCHED_OTHER 0, SCHED_BATCH 3, SCHED_IDLE 5), from /proc/<pid>/task/<tid>/stat. Each is the
// thread's own, which is why they are read for every thread and not for the process.
struct ThreadState {
    int tid    = 0;
    int nice   = 0;
    int policy = 0;
};

std::vector<ThreadState> threads_of(pid_t pid) {
    std::vector<ThreadState> threads;
    std::error_code ec;
    for (const auto& entry :
         std::filesystem::directory_iterator("/proc/" + std::to_string(pid) + "/task", ec)) {
        std::ifstream stat(entry.path() / "stat");
        std::string line;
        if (!std::getline(stat, line)) {
            continue;  // the thread ended meanwhile
        }
        // "tid (comm) state ppid ...": comm can hold spaces and parentheses, so the fields are
        // counted from the last ')'. After it, state is field 3: nice is field 19, policy 41.
        const std::size_t close = line.rfind(')');
        if (close == std::string::npos) {
            continue;
        }
        std::istringstream rest(line.substr(close + 1));
        std::vector<std::string> fields;
        for (std::string field; rest >> field;) {
            fields.push_back(field);
        }
        if (fields.size() < 39) {
            continue;
        }
        ThreadState thread;
        thread.tid    = std::stoi(entry.path().filename().string());
        thread.nice   = std::stoi(fields[16]);
        thread.policy = std::stoi(fields[38]);
        threads.push_back(thread);
    }
    return threads;
}

// The current soft limit of the process, from /proc/<pid>/limits ("Max data size  N  N  bytes").
std::uint64_t soft_limit_of(pid_t pid, const std::string& name) {
    std::ifstream limits("/proc/" + std::to_string(pid) + "/limits");
    for (std::string line; std::getline(limits, line);) {
        if (line.compare(0, name.size(), name) == 0) {
            std::istringstream fields(line.substr(name.size()));
            std::string soft;
            fields >> soft;
            return soft == "unlimited" ? UINT64_MAX : std::stoull(soft);
        }
    }
    return 0;
}

// A socket that listens on an ephemeral loopback port, to make that port taken.
class PortHolder {
public:
    PortHolder() {
        fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in addr{};
        addr.sin_family      = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (::bind(fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0 &&
            ::listen(fd_, 4) == 0) {
            socklen_t length = sizeof(addr);
            ::getsockname(fd_, reinterpret_cast<sockaddr*>(&addr), &length);
            port_ = ntohs(addr.sin_port);
        }
    }
    ~PortHolder() {
        if (fd_ >= 0) {
            ::close(fd_);
        }
    }
    PortHolder(const PortHolder&)            = delete;
    PortHolder& operator=(const PortHolder&) = delete;
    std::uint16_t port() const { return port_; }

private:
    int fd_             = -1;
    std::uint16_t port_ = 0;
};

// Asks /api/v1/status until `rt.state` is `wanted`, for up to `timeout_ms`.
bool state_becomes(std::uint16_t port, const std::string& wanted, int timeout_ms,
                   json* last = nullptr) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    json body;
    while (std::chrono::steady_clock::now() < deadline) {
        const auto r = http_exchange(port, "GET", "/api/v1/status");
        if (r.status == 200) {
            body = json::parse(r.body, nullptr, false);
            if (body.is_object() && body["rt"]["state"] == wanted) {
                if (last != nullptr) {
                    *last = body;
                }
                return true;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    if (last != nullptr) {
        *last = body;
    }
    return false;
}

}  // namespace

// ---- the command line --------------------------------------------------------------

TEST(DaemonProcess, HelpAndVersionPrintAndExitZero) {
    std::string out;
    std::string err;
    EXPECT_EQ(run_to_exit({"--help"}, &out, &err), 0);
    EXPECT_NE(out.find("usage: webhmid"), std::string::npos) << out;

    EXPECT_EQ(run_to_exit({"--version"}, &out, &err), 0);
    EXPECT_NE(out.find(std::string("webhmid ") + webhmi::version()), std::string::npos) << out;
}

TEST(DaemonProcess, ABadCommandLineIsExit2WithTheReasonAndTheUsage) {
    for (const std::vector<std::string>& args : {std::vector<std::string>{"--no-such-option"},
                                                 {"--port", "70000"},
                                                 {"--port"},
                                                 {"--threads", "0"},
                                                 {"--stale-ms", "soon"}}) {
        std::string out;
        std::string err;
        EXPECT_EQ(run_to_exit(args, &out, &err), 2) << args[0];
        EXPECT_NE(err.find("webhmid:"), std::string::npos) << err;
        EXPECT_NE(err.find("usage:"), std::string::npos) << err;
        EXPECT_TRUE(out.find("listening") == std::string::npos) << "it never started";
    }
}

// ---- starting and stopping -----------------------------------------------------------

TEST(DaemonProcess, StartsWithNoRtSideSaysSoAndStopsCleanlyOnSigterm) {
    ChildProcess daemon;
    ASSERT_TRUE(daemon.start(daemon_command({"--port", "0", "--region", unique_region()})));
    const std::uint16_t port = port_of(&daemon);
    ASSERT_NE(port, 0) << "stdout: " << daemon.stdout_text() << "stderr: " << daemon.stderr_text();

    EXPECT_EQ(http_exchange(port, "GET", "/api/v1/health").status, 200);
    const auto status = http_exchange(port, "GET", "/api/v1/status");
    ASSERT_EQ(status.status, 200);
    EXPECT_EQ(json::parse(status.body)["rt"]["state"], "disconnected");

    ASSERT_TRUE(daemon.send_signal(SIGTERM));
    int code = -99;
    ASSERT_TRUE(daemon.wait_exit(kStopMs, &code)) << "it did not stop";
    EXPECT_EQ(code, 0)
        << "stopped by a signal is a success, not a failure: systemd must not restart it";
    EXPECT_NE(daemon.stderr_text().find("SIGTERM"), std::string::npos) << daemon.stderr_text();
    EXPECT_EQ(http_exchange(port, "GET", "/api/v1/health").status, 0) << "nothing listens any more";
}

TEST(DaemonProcess, SigintStopsItCleanlyToo) {
    ChildProcess daemon;
    ASSERT_TRUE(daemon.start(daemon_command({"--port", "0", "--region", unique_region()})));
    ASSERT_NE(port_of(&daemon), 0);
    ASSERT_TRUE(daemon.send_signal(SIGINT));
    int code = -99;
    ASSERT_TRUE(daemon.wait_exit(kStopMs, &code));
    EXPECT_EQ(code, 0);
    EXPECT_NE(daemon.stderr_text().find("SIGINT"), std::string::npos);
}

TEST(DaemonProcess, ASignalBurstStillEndsInOneCleanExit) {
    ChildProcess daemon;
    ASSERT_TRUE(daemon.start(daemon_command({"--port", "0", "--region", unique_region()})));
    ASSERT_NE(port_of(&daemon), 0);
    for (int i = 0; i < 5; ++i) {
        daemon.send_signal(SIGTERM);
        daemon.send_signal(SIGINT);
    }
    int code = -99;
    ASSERT_TRUE(daemon.wait_exit(kStopMs, &code));
    EXPECT_EQ(code, 0);
}

TEST(DaemonProcess, AnIdleConnectionDoesNotHoldTheDaemonUpWhenItIsToStop) {
    ChildProcess daemon;
    ASSERT_TRUE(daemon.start(daemon_command({"--port", "0", "--region", unique_region()})));
    const std::uint16_t port = port_of(&daemon);
    ASSERT_NE(port, 0);

    // A client that connected and says nothing must not keep the daemon alive.
    webhmi::testing_support::TcpClient idle;
    ASSERT_TRUE(idle.connect_to(port));

    ASSERT_TRUE(daemon.send_signal(SIGTERM));
    int code = -99;
    ASSERT_TRUE(daemon.wait_exit(kStopMs, &code)) << "an idle connection held the daemon up";
    EXPECT_EQ(code, 0);
}

// ---- what stops it from starting ---------------------------------------------------------

TEST(DaemonProcess, ATakenPortIsExit1NamingThePort) {
    const PortHolder holder;
    ASSERT_NE(holder.port(), 0);
    std::string out;
    std::string err;
    EXPECT_EQ(run_to_exit({"--port", std::to_string(holder.port()), "--region", unique_region()},
                          &out, &err),
              1);
    EXPECT_NE(err.find("cannot start"), std::string::npos) << err;
    EXPECT_NE(err.find(std::to_string(holder.port())), std::string::npos) << err;
    EXPECT_EQ(out.find("listening"), std::string::npos);
}

TEST(DaemonProcess, ConfigurationThatCannotWorkIsExit1AndNeverListens) {
    const TempTree tree;  // an empty front-end directory
    const struct {
        std::vector<std::string> args;
        const char* message;
    } cases[] = {
        {{"--port", "0", "--region", "no-slash"}, "region name"},
        {{"--port", "0", "--auth", "basic"}, "'basic'"},
        {{"--port", "0", "--static-dir", "/nonexistent/webhmi-front-end"}, "nonexistent"},
        {{"--port", "0", "--static-dir", "TREE"}, "nothing to serve"},
        // Not the loopback, so it needs a login and the names it is served under.
        {{"--port", "0", "--listen", "0.0.0.0"}, "auth.mode: none is only for"},
        {{"--port", "0", "--listen", "0.0.0.0"}, "server.allowed_hosts: is needed"},
        {{"--port", "0", "--listen", "not an address"}, "server.allowed_hosts"},
    };
    for (const auto& c : cases) {
        std::vector<std::string> args = c.args;
        for (std::string& a : args) {
            if (a == "TREE") {
                a = tree.site().string();
            }
        }
        std::string out;
        std::string err;
        EXPECT_EQ(run_to_exit(args, &out, &err), 1) << c.message;
        EXPECT_NE(err.find(c.message), std::string::npos) << err;
        EXPECT_EQ(out.find("listening"), std::string::npos) << c.message;
    }
}

// ---- serving ------------------------------------------------------------------------------

TEST(DaemonProcess, ServesTheFrontEndItWasGivenAndSaysWhatItLoaded) {
    const TempTree tree;
    tree.write_site("index.html", "<html>hmi</html>");
    tree.write_site(".secret", "TOP-SECRET");
    ChildProcess daemon;
    ASSERT_TRUE(daemon.start(daemon_command(
        {"--port", "0", "--region", unique_region(), "--static-dir", tree.site().string()})));
    const std::uint16_t port = port_of(&daemon);
    ASSERT_NE(port, 0) << daemon.stderr_text();

    EXPECT_EQ(http_exchange(port, "GET", "/").body, "<html>hmi</html>");
    EXPECT_EQ(http_exchange(port, "GET", "/.secret").status, 404);
    const std::string err = daemon.stderr_text();
    EXPECT_NE(err.find("1 files"), std::string::npos) << err;
    EXPECT_NE(err.find("left out /.secret"), std::string::npos) << err;
    daemon.send_signal(SIGTERM);
    int code = -99;
    EXPECT_TRUE(daemon.wait_exit(kStopMs, &code));
}

// ---- the whole path: a real-time process, the daemon, an HTTP client ---------------------------

// The whole path, as three programs and with nothing of ours between them: the RT simulator writes
// events into the ring in shared memory, the daemon's pump takes them off, and a WebSocket client
// reads them, at the rate of the profile and as the document says they are; and when the RT process
// is replaced by another, the same client's connection carries on with the new one's events.
TEST(DaemonProcess, TheTelemetryOfTheRtProcessReachesAWebSocketClientAndFollowsItsRestarts) {
    const std::string region = unique_region();
    ChildProcess daemon;
    ASSERT_TRUE(daemon.start(daemon_command({"--port", "0", "--region", region})));
    const std::uint16_t port = port_of(&daemon);
    ASSERT_NE(port, 0) << daemon.stderr_text();
    WsRawClient client;
    int upgrade = 0;
    ASSERT_TRUE(client.open(port, "/api/v1/telemetry", &upgrade)) << upgrade;

    // The shared profile: 10 Hz. Frames carry the signals the simulator produces.
    const auto first_frame = [&](int timeout_ms) {
        std::string text;
        json frame;
        if (client.read_text(&text, timeout_ms)) {
            frame = json::parse(text);
        }
        return frame;
    };
    {
        ChildProcess rt;
        ASSERT_TRUE(rt.start(sim_command({"--name", region, "--duration-ms", "60000", "--quiet"})));
        const json frame = first_frame(60000);
        ASSERT_TRUE(frame.is_object()) << "no frame from the RT process: " << daemon.stderr_text();
        EXPECT_EQ(frame["v"], 1);
        EXPECT_EQ(frame["type"], "telemetry");
        EXPECT_FALSE(frame["signals"].empty());
        EXPECT_TRUE(telemetry_problems("TelemetryFrame", frame.dump()).empty()) << frame.dump();
        rt.send_signal(SIGTERM);
        int code = -99;
        ASSERT_TRUE(rt.wait_exit(kStopMs, &code));
    }

    // A new RT process, with a new region: the daemon finds it, and the connection that was open
    // all the while gets its events. What is from the new one is told by its clock: the time of its
    // events is after the time the old one was gone, and the clock is the same.
    const std::uint64_t gone_at = webhmi::bridge::monotonic_ns();
    ChildProcess again;
    ASSERT_TRUE(again.start(sim_command({"--name", region, "--duration-ms", "60000", "--quiet"})));
    bool from_the_new_one = false;
    for (int i = 0; i < 600 && !from_the_new_one; ++i) {
        const json frame = first_frame(100);  // those of the old one may still be on the way
        from_the_new_one = frame.is_object() && frame["ts_ns"].get<std::uint64_t>() > gone_at;
    }
    EXPECT_TRUE(from_the_new_one) << "the same connection, and the RT process that came after";

    again.send_signal(SIGTERM);
    int code = -99;
    EXPECT_TRUE(again.wait_exit(kStopMs, &code));
    daemon.send_signal(SIGTERM);
    EXPECT_TRUE(daemon.wait_exit(kStopMs, &code));
    EXPECT_EQ(code, 0);
    EXPECT_TRUE(client.wait_for_close(2000)) << "and the client was told the daemon went";
}

TEST(DaemonProcess, ShowsWhatTheRtProcessDoesAndFollowsItsRestarts) {
    const std::string region = unique_region();
    ChildProcess daemon;
    ASSERT_TRUE(
        daemon.start(daemon_command({"--port", "0", "--region", region, "--stale-ms", "500"})));
    const std::uint16_t port = port_of(&daemon);
    ASSERT_NE(port, 0) << daemon.stderr_text();
    ASSERT_TRUE(state_becomes(port, "disconnected", 5000)) << "nothing running yet";

    // The RT side starts, after the web side.
    {
        ChildProcess rt;
        ASSERT_TRUE(rt.start(sim_command({"--name", region, "--duration-ms", "60000", "--quiet"})));
        json first;
        ASSERT_TRUE(state_becomes(port, "ok", kStartMs, &first)) << first.dump();
        const std::uint64_t cycles = first["status"]["cycle_count"].get<std::uint64_t>();
        EXPECT_GT(first["telemetry"]["capacity"].get<int>(), 0);

        // Until it has advanced, not for a time that is enough on one machine and not on a
        // loaded one or under an emulator.
        json later;
        for (int i = 0; i < 500; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            later = json::parse(http_exchange(port, "GET", "/api/v1/status").body);
            if (later["status"]["cycle_count"].get<std::uint64_t>() > cycles) {
                break;
            }
        }
        EXPECT_GT(later["status"]["cycle_count"].get<std::uint64_t>(), cycles)
            << "the RT process is running and the API shows it advance";

        // The RT side goes away.
        rt.send_signal(SIGTERM);
        int rt_code = -99;
        ASSERT_TRUE(rt.wait_exit(kStopMs, &rt_code));
    }
    json gone;
    EXPECT_TRUE(state_becomes(port, "stale", kStartMs, &gone)) << gone.dump();
    EXPECT_EQ(http_exchange(port, "GET", "/api/v1/health").status, 200) << "the web side is up";

    // It comes back, as a new process with a new region, and the web side finds it.
    ChildProcess again;
    ASSERT_TRUE(again.start(sim_command({"--name", region, "--duration-ms", "60000", "--quiet"})));
    json back;
    EXPECT_TRUE(state_becomes(port, "ok", 60000, &back)) << back.dump();

    again.send_signal(SIGTERM);
    int code = -99;
    EXPECT_TRUE(again.wait_exit(kStopMs, &code));
    daemon.send_signal(SIGTERM);
    EXPECT_TRUE(daemon.wait_exit(kStopMs, &code));
    EXPECT_EQ(code, 0);
}

// ---- the configuration: a profile, a file over it, the options over the file ----------------

namespace {

json print_config(const std::vector<std::string>& arguments, std::string* err = nullptr) {
    std::vector<std::string> args = arguments;
    args.emplace_back("--print-config");
    std::string out;
    std::string error;
    const int code = run_to_exit(args, &out, &error);
    if (err != nullptr) {
        *err = error;
    }
    EXPECT_EQ(code, 0) << error;
    EXPECT_EQ(out.find("listening"), std::string::npos) << "--print-config does not start it";
    return json::parse(out, nullptr, false);
}

}  // namespace

TEST(DaemonProcessConfig, APrintedConfigurationIsTheProfileAsItIs) {
    const json shared = print_config({});
    ASSERT_TRUE(shared.is_object());
    EXPECT_EQ(shared["profile"], "shared") << "the default";
    EXPECT_EQ(shared["server"]["threads"], 2);
    EXPECT_EQ(shared["resources"]["nice"], 10);

    const json minimal = print_config({"--profile", "minimal"});
    EXPECT_EQ(minimal["profile"], "minimal");
    EXPECT_EQ(minimal["server"]["threads"], 1);
    EXPECT_EQ(minimal["server"]["max_connections"], 4);
    EXPECT_EQ(minimal["resources"]["scheduler"], "batch");
    EXPECT_EQ(minimal["resources"]["nice"], 19);
    EXPECT_EQ(minimal["log"]["level"], "warn");
}

TEST(DaemonProcessConfig, TheFileGoesOverTheProfileAndTheOptionsOverTheFile) {
    const TempTree tree;
    TempTree::write(tree.outside(), "webhmi.json",
                    R"({"profile": "minimal", "server": {"port": 9090}, )"
                    R"("resources": {"cpu_affinity": [0]}})");
    const std::string file = (tree.outside() / "webhmi.json").string();

    const json from_file = print_config({"--config", file});
    EXPECT_EQ(from_file["profile"], "minimal") << "the file names the profile";
    EXPECT_EQ(from_file["server"]["port"], 9090);
    EXPECT_EQ(from_file["server"]["threads"], 1) << "what the file does not say is the profile's";
    EXPECT_EQ(from_file["resources"]["cpu_affinity"], json::array({0}));

    const json named = print_config({"--config", file, "--profile", "dedicated"});
    EXPECT_EQ(named["profile"], "dedicated") << "--profile wins over the file's";
    EXPECT_EQ(named["server"]["threads"], 4);
    EXPECT_EQ(named["server"]["port"], 9090) << "but the rest of the file still applies";

    const json overridden = print_config({"--config", file, "--port", "7070", "--threads", "1"});
    EXPECT_EQ(overridden["server"]["port"], 7070) << "an option wins over the file";
    EXPECT_EQ(overridden["server"]["threads"], 1);
}

TEST(DaemonProcessConfig, WhatIsPrintedCanBeReadBackAndGivesTheSameConfiguration) {
    const TempTree tree;
    const json first = print_config({"--profile", "dedicated", "--port", "0", "--auth", "none"});
    TempTree::write(tree.outside(), "printed.json", first.dump());
    const json again = print_config({"--config", (tree.outside() / "printed.json").string()});
    EXPECT_EQ(again, first);
}

TEST(DaemonProcessConfig, ABadFileIsExit1WithTheProblemsOfEachRoundAndNeverListens) {
    const TempTree tree;
    // Reading: a key that is not known, a value of the wrong type, a nice that is not a number.
    TempTree::write(tree.outside(), "read.json",
                    R"({"server": {"thread": 4, "port": "80"}, "resources": {"nice": "low"}})");
    std::string out;
    std::string err;
    EXPECT_EQ(run_to_exit({"--config", (tree.outside() / "read.json").string()}, &out, &err), 1);
    EXPECT_NE(err.find("cannot start"), std::string::npos) << err;
    EXPECT_NE(err.find("server.thread"), std::string::npos) << err;
    EXPECT_NE(err.find("server.port"), std::string::npos) << err;
    EXPECT_NE(err.find("resources.nice"), std::string::npos) << "all of the round: " << err;
    EXPECT_EQ(out.find("listening"), std::string::npos);

    // Once it reads: the ranges and what contradicts what, together.
    TempTree::write(tree.outside(), "range.json",
                    R"({"server": {"threads": 0, "max_connections": 100000}, )"
                    R"("resources": {"nice": 20}})");
    EXPECT_EQ(run_to_exit({"--config", (tree.outside() / "range.json").string()}, &out, &err), 1);
    EXPECT_NE(err.find("server.threads"), std::string::npos) << err;
    EXPECT_NE(err.find("server.max_connections"), std::string::npos) << err;
    EXPECT_NE(err.find("resources.nice"), std::string::npos) << err;
    EXPECT_EQ(err.find("server.thread:"), std::string::npos) << "the first round is gone";
    EXPECT_EQ(out.find("listening"), std::string::npos);
}

TEST(DaemonProcessConfig, AFileThatIsNotThereAndAProfileThatDoesNotExistAreExit1) {
    std::string out;
    std::string err;
    EXPECT_EQ(run_to_exit({"--config", "/nonexistent/webhmi.json"}, &out, &err), 1);
    EXPECT_NE(err.find("/nonexistent/webhmi.json"), std::string::npos) << err;

    EXPECT_EQ(run_to_exit({"--profile", "turbo"}, &out, &err), 1);
    EXPECT_NE(err.find("turbo"), std::string::npos) << err;
    EXPECT_EQ(out.find("listening"), std::string::npos);
}

TEST(DaemonProcessConfig, AnOptionThatContradictsTheProfileIsRefusedNotQuietlyClamped) {
    std::string out;
    std::string err;
    // The minimal profile holds 4 connections: 8 threads cannot be served by them.
    EXPECT_EQ(run_to_exit({"--profile", "minimal", "--threads", "8"}, &out, &err), 1);
    EXPECT_NE(err.find("server.threads"), std::string::npos) << err;
    EXPECT_NE(err.find("max_connections"), std::string::npos) << err;
}

// ---- the profile, put into effect on the real process -----------------------------------------

TEST(DaemonProcessResources, TheProfileIsInEffectOnTheMainThreadAndOnTheThreadsOfTheServer) {
#ifdef WEBHMI_EMULATED
    GTEST_SKIP() << "under qemu-user the threads of the emulator, which start first, are the ones "
                    "that /proc shows";
#endif
    const struct {
        const char* profile;
        int nice;
        int policy;
        bool says_so;  // its log level shows what was applied
    } cases[] = {{"shared", 10, 0, true}, {"minimal", 19, 3, false}};
    for (const auto& c : cases) {
        ChildProcess daemon;
        ASSERT_TRUE(daemon.start(
            daemon_command({"--profile", c.profile, "--port", "0", "--region", unique_region()})))
            << c.profile;
        ASSERT_NE(port_of(&daemon), 0) << c.profile << ": " << daemon.stderr_text();

        const std::vector<ThreadState> threads = threads_of(daemon.pid());
        // The main thread, the one that listens and each serving thread: at least the main one
        // and the serving ones, which are made after the settings are applied.
        const std::size_t serving    = c.nice == 10 ? 2 : 1;
        std::size_t with_the_profile = 0;
        for (const ThreadState& t : threads) {
            if (t.nice == c.nice && t.policy == c.policy) {
                ++with_the_profile;
            }
            if (t.tid == daemon.pid()) {
                EXPECT_EQ(t.nice, c.nice) << c.profile << ": main thread";
                EXPECT_EQ(t.policy, c.policy) << c.profile << ": main thread";
            }
#ifndef WEBHMI_SANITIZED
            EXPECT_EQ(t.nice, c.nice) << c.profile << ": thread " << t.tid;
            EXPECT_EQ(t.policy, c.policy) << c.profile << ": thread " << t.tid;
#endif
        }
        EXPECT_GE(with_the_profile, 1 + serving)
            << c.profile << ": the settings are applied before the threads of the server exist";

        const std::string err = daemon.stderr_text();
        EXPECT_EQ(err.find("applied: nice " + std::to_string(c.nice)) != std::string::npos,
                  c.says_so)
            << c.profile << ": " << err;
        EXPECT_EQ(soft_limit_of(daemon.pid(), "Max open files"),
                  c.nice == 10 ? 16U + 64U : 4U + 64U)
            << c.profile << ": the connections of the profile and the room the process needs";

        daemon.send_signal(SIGTERM);
        int code = -99;
        EXPECT_TRUE(daemon.wait_exit(kStopMs, &code));
        EXPECT_EQ(code, 0);
    }
}

TEST(DaemonProcessResources, ACpuThatIsNotThereIsExit1AndItNeverListens) {
    const TempTree tree;
    TempTree::write(tree.outside(), "cpu.json", R"({"resources": {"cpu_affinity": [1023]}})");
    std::string out;
    std::string err;
    EXPECT_EQ(run_to_exit({"--config", (tree.outside() / "cpu.json").string(), "--port", "0",
                           "--region", unique_region()},
                          &out, &err),
              1);
    EXPECT_NE(err.find("cannot apply the resource settings"), std::string::npos) << err;
    EXPECT_NE(err.find("CPUs 1023"), std::string::npos) << err;
    EXPECT_EQ(out.find("listening"), std::string::npos)
        << "asked to leave the real-time side its CPUs and unable to, it does not run as if it had";
}

// The floor of the memory limit is made of the stacks of the threads, 8 MiB each, and the daemon
// sets that size itself. It did not, once: the stacks were whatever `ulimit -s` the process had
// (glibc reads it when the process starts), and on a machine whose limit was 16 MiB the minimal
// profile at its floor aborted creating its threads, which is what CI found. So the same daemon
// is started with the limit it was given and with a stack limit of 64 MiB, and at the floor it
// must run in both.
TEST(DaemonProcessResources, AMemoryLimitAtTheFloorStillRunsTheDaemonWhateverTheStackLimit) {
#if defined(WEBHMI_EMULATED) || defined(WEBHMI_SANITIZED)
    GTEST_SKIP() << "the emulator's and the sanitizer's own mappings count against the limit";
#endif
    const TempTree tree;
    tree.write_site("index.html", "<html>hmi</html>");
    // minimal: one serving thread and one WebSocket, so the floor is (1 + 1 + 3) * 8 + 8 = 48 MiB.
    constexpr std::uint64_t kFloor = std::uint64_t{48} * 1024 * 1024;
    TempTree::write(tree.outside(), "mem.json",
                    R"({"profile": "minimal", "resources": {"memory_limit_bytes": )" +
                        std::to_string(kFloor) + "}}");

    const char* const kPrlimit = "/usr/bin/prlimit";
    constexpr rlim_t kBigStack = rlim_t{64} * 1024 * 1024;
    // Raising the soft limit needs a hard limit that allows it: a shell that was started with
    // `ulimit -s 8192` set both, and there the variant with a bigger stack cannot be made.
    rlimit stack_limit;
    const bool may_raise_stack =
        ::getrlimit(RLIMIT_STACK, &stack_limit) == 0 &&
        (stack_limit.rlim_max == RLIM_INFINITY || stack_limit.rlim_max >= kBigStack);
    std::vector<std::vector<std::string>> prefixes = {{}};  // as the test runs
    if (may_raise_stack && ::access(kPrlimit, X_OK) == 0) {
        prefixes.push_back({kPrlimit, "--stack=67108864"});
    }
    for (const std::vector<std::string>& prefix : prefixes) {
        const std::string how =
            prefix.empty() ? "the stack limit it has" : "a stack limit of 64 MiB";
        std::vector<std::string> command = prefix;
        for (const std::string& word :
             daemon_command({"--config", (tree.outside() / "mem.json").string(), "--port", "0",
                             "--region", unique_region(), "--static-dir", tree.site().string()})) {
            command.push_back(word);
        }
        ChildProcess daemon;
        ASSERT_TRUE(daemon.start(command)) << how;
        const std::uint16_t port = port_of(&daemon);
        ASSERT_NE(port, 0) << how
                           << ", at the floor of the configuration: " << daemon.stderr_text();
        EXPECT_EQ(soft_limit_of(daemon.pid(), "Max data size"), kFloor) << how;
        EXPECT_EQ(http_exchange(port, "GET", "/").body, "<html>hmi</html>") << how;
        EXPECT_EQ(http_exchange(port, "GET", "/api/v1/status").status, 200) << how;
        for (int i = 0; i < 50; ++i) {
            ASSERT_EQ(http_exchange(port, "GET", "/api/v1/health").status, 200) << how << " " << i;
        }
        // The floor counts the thread of the one WebSocket this profile admits, and the pump's: a
        // client at the floor is served, and answers a ping, so its thread runs under the limit.
        WsRawClient client;
        int upgrade = 0;
        ASSERT_TRUE(client.open(port, "/api/v1/telemetry", &upgrade)) << how << ": " << upgrade;
        ASSERT_TRUE(client.send_text(R"({"v":1,"type":"ping"})")) << how;
        std::string pong;
        ASSERT_TRUE(client.read_text(&pong, 5000)) << how << ": " << daemon.stderr_text();
        EXPECT_EQ(pong, R"({"v":1,"type":"pong"})") << how;
        EXPECT_EQ(http_exchange(port, "GET", "/api/v1/health").status, 200)
            << how << ": and the thread that serves requests is still there";
        daemon.send_signal(SIGTERM);
        int code = -99;
        EXPECT_TRUE(daemon.wait_exit(kStopMs, &code)) << how;
        EXPECT_EQ(code, 0) << how;
    }
}

// A process that cannot give the daemon its threads (here: a limit on memory below what one stack
// asks for, set from outside, as a service manager's MemoryMax= or a ulimit would) is told so and
// stops with the status of "could not start", and does not abort.
TEST(DaemonProcessResources, AProcessWithoutRoomForItsThreadsStopsWithAnErrorAndDoesNotAbort) {
#if defined(WEBHMI_EMULATED) || defined(WEBHMI_SANITIZED)
    GTEST_SKIP() << "the emulator's and the sanitizer's own mappings count against the limit";
#endif
    const char* const kPrlimit = "/usr/bin/prlimit";
    if (::access(kPrlimit, X_OK) != 0) {
        GTEST_SKIP() << "no prlimit to limit the daemon from outside";
    }
    std::vector<std::string> command = {kPrlimit,
                                        "--data=12582912"};  // 12 MiB: one stack and a bit
    for (const std::string& word :
         daemon_command({"--profile", "dedicated", "--port", "0", "--region", unique_region()})) {
        command.push_back(word);
    }
    ChildProcess daemon;
    ASSERT_TRUE(daemon.start(command));
    int code = -99;
    ASSERT_TRUE(daemon.wait_exit(kStartMs, &code)) << "it did not stop";
    const std::string err = daemon.stderr_text();
    EXPECT_EQ(code, 1) << "exit 1 is 'could not start', and not a signal (" << code << "): " << err;
    EXPECT_NE(err.find("cannot start"), std::string::npos) << err;
    EXPECT_NE(err.find("cannot create"), std::string::npos) << err;
    EXPECT_EQ(err.find("terminate called"), std::string::npos) << err;
    EXPECT_EQ(daemon.stdout_text().find("listening"), std::string::npos);
}

// The same with room for the serving threads (four of 8 MiB, the dedicated profile) and none for
// the one that listens, which is made after them.
TEST(DaemonProcessResources, AProcessWithoutRoomForTheListeningThreadStopsWithAnErrorToo) {
#if defined(WEBHMI_EMULATED) || defined(WEBHMI_SANITIZED)
    GTEST_SKIP() << "the emulator's and the sanitizer's own mappings count against the limit";
#endif
    const char* const kPrlimit = "/usr/bin/prlimit";
    if (::access(kPrlimit, X_OK) != 0) {
        GTEST_SKIP() << "no prlimit to limit the daemon from outside";
    }
    // Four stacks of 8 MiB and what the process has besides (about 1 MiB), and not a fifth.
    std::vector<std::string> command = {kPrlimit, "--data=37748736"};  // 36 MiB
    for (const std::string& word :
         daemon_command({"--profile", "dedicated", "--port", "0", "--region", unique_region()})) {
        command.push_back(word);
    }
    ChildProcess daemon;
    ASSERT_TRUE(daemon.start(command));
    int code = -99;
    ASSERT_TRUE(daemon.wait_exit(kStartMs, &code)) << "it did not stop";
    const std::string err = daemon.stderr_text();
    if (err.find("cannot create the 4 serving threads") != std::string::npos) {
        GTEST_SKIP() << "this process has more than 4 MiB besides its stacks, and fails earlier: "
                     << err;
    }
    EXPECT_EQ(code, 1) << err;
    EXPECT_NE(err.find("cannot create the listening thread"), std::string::npos) << err;
    EXPECT_EQ(err.find("terminate called"), std::string::npos) << err;
}
