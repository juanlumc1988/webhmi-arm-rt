// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.

#include <fcntl.h>
#include <termios.h>
#include <unistd.h>

#include <cstddef>
#include <iostream>
#include <string>
#include <vector>

#include "passwd/passwd.h"

namespace {

// Writes to the terminal what the person has to read. If that fails there is nothing to say it
// with, and the password is still read.
void put(int fd, const char* text, std::size_t size) {
    const auto written = ::write(fd, text, size);
    static_cast<void>(written);
}

// One line from the terminal, without echo. False if there is no terminal.
bool read_hidden(int fd, const char* prompt, std::string* out) {
    termios saved{};
    if (::tcgetattr(fd, &saved) != 0) {
        return false;
    }
    termios quiet = saved;
    quiet.c_lflag &= static_cast<tcflag_t>(~ECHO);
    if (::tcsetattr(fd, TCSAFLUSH, &quiet) != 0) {
        return false;
    }
    put(fd, prompt, std::char_traits<char>::length(prompt));
    out->clear();
    char c = 0;
    while (::read(fd, &c, 1) == 1 && c != '\n') {
        out->push_back(c);
    }
    put(fd, "\n", 1);
    ::tcsetattr(fd, TCSAFLUSH, &saved);
    return true;
}

bool ask(std::string* password, std::ostream& err) {
    const int fd = ::open("/dev/tty", O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        err << "webhmi-passwd: there is no terminal; use --stdin\n";
        return false;
    }
    std::string again;
    const bool ok = read_hidden(fd, "Password: ", password) && read_hidden(fd, "Again: ", &again);
    ::close(fd);
    if (!ok) {
        err << "webhmi-passwd: could not read from the terminal; use --stdin\n";
        return false;
    }
    if (*password != again) {
        err << "webhmi-passwd: the two are not the same\n";
        return false;
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    const std::vector<std::string> args(argv + 1, argv + argc);
    webhmi::passwd::Environment env;
    env.ask     = ask;
    env.time_us = webhmi::passwd::measure_us;
    return webhmi::passwd::run(args, std::cin, std::cout, std::cerr, env);
}
