// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// Test support: a program run as a child process, with what it writes captured,
// to be signalled and waited for. Used to run the real executables (webhmid, the
// RT simulator) the way a user or systemd would, which is the only way to test
// what they do with signals, exit status and their command line.

#ifndef WEBHMI_TESTS_CHILD_PROCESS_H
#define WEBHMI_TESTS_CHILD_PROCESS_H

#include <fcntl.h>
#include <poll.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdlib>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace webhmi {
namespace testing_support {

// The command that runs a built executable: through the emulator when the build
// is a cross build (CMAKE_CROSSCOMPILING_EMULATOR, '|'-separated), directly
// otherwise.
inline std::vector<std::string> command_for(const std::string& emulator_joined,
                                            const std::string& executable,
                                            const std::vector<std::string>& arguments) {
    std::vector<std::string> argv;
    std::istringstream words(emulator_joined);
    for (std::string word; std::getline(words, word, '|');) {
        if (!word.empty()) {
            argv.push_back(word);
        }
    }
    argv.push_back(executable);
    argv.insert(argv.end(), arguments.begin(), arguments.end());
    return argv;
}

class ChildProcess {
public:
    ChildProcess() = default;
    ~ChildProcess() { terminate(); }
    ChildProcess(const ChildProcess&)            = delete;
    ChildProcess& operator=(const ChildProcess&) = delete;

    // Starts `argv` (argv[0] is the program). False if it could not be started.
    bool start(const std::vector<std::string>& argv) {
        int out[2];
        int err[2];
        if (::pipe2(out, O_CLOEXEC) != 0) {
            return false;
        }
        if (::pipe2(err, O_CLOEXEC) != 0) {
            ::close(out[0]);
            ::close(out[1]);
            return false;
        }
        std::vector<char*> raw;
        raw.reserve(argv.size() + 1);
        for (const std::string& a : argv) {
            raw.push_back(const_cast<char*>(a.c_str()));
        }
        raw.push_back(nullptr);

        pid_ = ::fork();
        if (pid_ < 0) {
            ::close(out[0]);
            ::close(out[1]);
            ::close(err[0]);
            ::close(err[1]);
            return false;
        }
        if (pid_ == 0) {
            ::dup2(out[1], STDOUT_FILENO);
            ::dup2(err[1], STDERR_FILENO);
            ::execv(raw[0], raw.data());
            ::_exit(127);
        }
        ::close(out[1]);
        ::close(err[1]);
        out_fd_ = out[0];
        err_fd_ = err[0];
        return true;
    }

    // Waits until what the child has written to stdout holds `needle` (the whole
    // line it is in is returned), or `timeout_ms` passes, or it closes stdout.
    bool wait_for_stdout(const std::string& needle, int timeout_ms, std::string* line) {
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        for (;;) {
            const std::size_t at = out_.find(needle);
            if (at != std::string::npos) {
                const std::size_t start = out_.rfind('\n', at);
                const std::size_t end   = out_.find('\n', at);
                if (line != nullptr) {
                    *line = out_.substr(start == std::string::npos ? 0 : start + 1,
                                        end == std::string::npos ? std::string::npos
                                                                 : end - (start + 1));
                }
                return true;
            }
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                                  deadline - std::chrono::steady_clock::now())
                                  .count();
            if (left <= 0 || !pump(static_cast<int>(left))) {
                return out_.find(needle) != std::string::npos;
            }
        }
    }

    // The process id while it runs, to read what the system says of it (/proc/<pid>).
    pid_t pid() const { return pid_; }

    bool send_signal(int signal_number) const {
        return pid_ > 0 && ::kill(pid_, signal_number) == 0;
    }

    // Waits for the child to end. `*exit_code` is its exit status, or -signal if
    // a signal killed it. False if it is still running after `timeout_ms`.
    bool wait_exit(int timeout_ms, int* exit_code) {
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        for (;;) {
            int status       = 0;
            const pid_t done = ::waitpid(pid_, &status, WNOHANG);
            if (done == pid_) {
                pid_ = -1;
                if (exit_code != nullptr) {
                    *exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -WTERMSIG(status);
                }
                drain();
                return true;
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                return false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }

    // Everything written so far, after reading what is waiting.
    std::string stdout_text() {
        drain();
        return out_;
    }
    std::string stderr_text() {
        drain();
        return err_;
    }

    // Ends the child if it is still there, so that a failed test leaves nothing
    // running.
    void terminate() {
        if (pid_ > 0) {
            ::kill(pid_, SIGKILL);
            int status = 0;
            ::waitpid(pid_, &status, 0);
            pid_ = -1;
        }
        close_fd(&out_fd_);
        close_fd(&err_fd_);
    }

private:
    static void close_fd(int* fd) {
        if (*fd >= 0) {
            ::close(*fd);
            *fd = -1;
        }
    }

    // Reads what is available on either pipe, waiting up to `timeout_ms` for
    // something. False when both are closed.
    bool pump(int timeout_ms) {
        pollfd fds[2] = {{out_fd_, POLLIN, 0}, {err_fd_, POLLIN, 0}};
        if (out_fd_ < 0 && err_fd_ < 0) {
            return false;
        }
        if (::poll(fds, 2, timeout_ms) <= 0) {
            return true;
        }
        read_some(&out_fd_, &out_);
        read_some(&err_fd_, &err_);
        return out_fd_ >= 0 || err_fd_ >= 0;
    }

    void drain() {
        while (out_fd_ >= 0 || err_fd_ >= 0) {
            pollfd fds[2] = {{out_fd_, POLLIN, 0}, {err_fd_, POLLIN, 0}};
            if (::poll(fds, 2, 0) <= 0) {
                return;
            }
            read_some(&out_fd_, &out_);
            read_some(&err_fd_, &err_);
        }
    }

    static void read_some(int* fd, std::string* into) {
        if (*fd < 0) {
            return;
        }
        pollfd p = {*fd, POLLIN, 0};
        if (::poll(&p, 1, 0) <= 0) {
            return;
        }
        char buffer[4096];
        const ssize_t n = ::read(*fd, buffer, sizeof(buffer));
        if (n > 0) {
            into->append(buffer, static_cast<std::size_t>(n));
        } else {
            ::close(*fd);
            *fd = -1;
        }
    }

    pid_t pid_  = -1;
    int out_fd_ = -1;
    int err_fd_ = -1;
    std::string out_;
    std::string err_;
};

}  // namespace testing_support
}  // namespace webhmi

#endif  // WEBHMI_TESTS_CHILD_PROCESS_H
