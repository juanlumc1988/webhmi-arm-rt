// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// Test support: run something that changes the process for good (its CPUs, its priority, its
// limits) in a child, so that the test process, and every test after it, is left as it was.

#ifndef WEBHMI_TESTS_CHILD_RUN_H
#define WEBHMI_TESTS_CHILD_RUN_H

#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

namespace webhmi {
namespace testing_support {

// Runs `body` in a forked child and returns the exit status it returned, or -1 if the child
// did not exit normally. The body must not use gtest: a failed assertion in a child is lost
// with it, so a failure is reported by returning a number that says which check it was.
template <typename Body> int in_child(Body body) {
    const pid_t pid = ::fork();
    if (pid == 0) {
        ::_exit(body());
    }
    int status = 0;
    if (pid < 0 || ::waitpid(pid, &status, 0) != pid || !WIFEXITED(status)) {
        return -1;
    }
    return WEXITSTATUS(status);
}

}  // namespace testing_support
}  // namespace webhmi

#endif  // WEBHMI_TESTS_CHILD_RUN_H
