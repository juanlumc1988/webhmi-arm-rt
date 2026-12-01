// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// webhmid as a program, started the way a user or systemd starts it: its command
// line, what it prints, how it reacts to signals, its exit status, and, with the
// RT simulator running as a process of its own, the whole path from the real-time
// side to an HTTP client.

#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <nlohmann/json.hpp>  // IWYU pragma: keep
#include <nlohmann/json_fwd.hpp>

#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "child_process.h"
#include "tcp_client.h"
#include "temp_tree.h"
#include "webhmi/core/version.h"

using nlohmann::json;
using webhmi::testing_support::ChildProcess;
using webhmi::testing_support::command_for;
using webhmi::testing_support::http_exchange;
using webhmi::testing_support::TempTree;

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
        {{"--port", "0", "--listen", "not an address"}, "cannot listen"},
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

        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        const json later = json::parse(http_exchange(port, "GET", "/api/v1/status").body);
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
