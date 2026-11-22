// Death-test for jText's contracts: calling the writer out of order must terminate
// (native contract_assert on gcc16 v002; the runtime check elsewhere), and the right
// order must not. With the contracts compiled out, the conditions must not be evaluated at all.

#include <jText.h>
#include "../src/contracts.hpp"

#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <sstream>
#include <sys/resource.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace jText::v002;

// Run `fn` in a forked child; true iff the child did not exit cleanly (a contract fired).
template <class Fn>
static bool child_terminates(Fn fn) {
    std::fflush(nullptr);
    const pid_t pid = fork();
    if (pid < 0) { std::perror("fork"); std::_Exit(2); }
    if (pid == 0) {
        // No core file: on a host that pipes cores to systemd-coredump, each abort waits
        // seconds for the dump, and a handful of them outlast the test timeout.
        const rlimit no_core{0, 0};
        setrlimit(RLIMIT_CORE, &no_core);
        fn();
        std::_Exit(0);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) { /* retry on EINTR */ }
    return !(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

int main() {
    int failures = 0;
    auto expect = [&](bool terminates, const char* what, auto fn) {
        if (child_terminates(fn) != terminates) {
            std::cerr << "FAIL: " << what << (terminates ? " did NOT terminate\n" : " terminated\n");
            ++failures;
        }
    };

    expect(false, "a Full file written in order", [] {
        std::ostringstream os;
        JTextWriter w(os);
        w.set_profile(JTextProfile::Full);
        w.set_header_comment(3, "why");
        w.write_header();
        w.begin_section("T");
        w.begin_fields();
        w.end_fields();
        w.begin_data();
        w.append_row(1, {"1", "a"});
        w.finalize();
    });
#if JTEXT_CONTRACTS_ENABLED
    expect(true, "set_purpose after the header", [] {
        std::ostringstream os;
        JTextWriter w(os);
        w.write_header();
        w.set_purpose("late");
    });
    expect(true, "set_profile after the header", [] {
        std::ostringstream os;
        JTextWriter w(os);
        w.write_header();
        w.set_profile(JTextProfile::Full);
    });
    expect(true, "set_header_comment on line 9", [] {
        std::ostringstream os;
        JTextWriter w(os);
        w.set_header_comment(9, "no such line");
    });
    expect(true, "begin_data in a Light file", [] {
        std::ostringstream os;
        JTextWriter w(os);
        w.begin_section("T");
        w.begin_data();
    });
    expect(true, "begin_fields outside a section", [] {
        std::ostringstream os;
        JTextWriter w(os);
        w.set_profile(JTextProfile::Full);
        w.begin_fields();
    });
    expect(true, "write_template after the Data block", [] {
        std::ostringstream os;
        JTextWriter w(os);
        w.set_profile(JTextProfile::Full);
        w.begin_section("T");
        w.begin_data();
        w.write_template("t", "body");
    });

    if (failures == 0) std::cout << "jText contracts — writer misuse terminates, the right order does not\n";
#else
    // Contracts compiled out (JTEXT_CONTRACTS_ENABLED=0): misuse is not caught, so the cases above
    // do not apply. The macros must still evaluate nothing.
    int evaluated = 0;
    auto mark = [&evaluated] { ++evaluated; return false; };
    JTEXT_ASSERT(mark());
    JTEXT_PRE(mark());
    JTEXT_POST(mark());
    if (evaluated != 0) {
        std::cerr << "FAIL: a compiled-out contract evaluated its condition\n";
        ++failures;
    }
    if (failures == 0) std::cout << "jText contracts compiled out — no condition evaluated, the right order runs\n";
#endif
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
