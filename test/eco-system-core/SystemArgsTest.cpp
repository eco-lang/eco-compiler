// An Elm program run inside a tool's own process must be given its own arguments, not the tool's. The tool hands them
// over with `eco_set_guest_argv`, which sets the *guest argv*, a command line that the System kernel reports in place
// of the process's own. If the kernel ignored it, kept it after it was cleared, or lost an argument, the program would
// silently get the wrong arguments. These tests are the "system-args" area of `eco-system-core-test`
// (EcoSystemCoreTest.hpp). They read the arguments back from the Elm value that `systemEnvironmentNow` builds.
//
// The guest argv is one setting for the whole process, and all areas may run in one process. So each test holds a
// `ClearGuestArgv`, which clears the setting when the test ends. The process's own command line is taken from
// `g_coreMainArgv`.
//
// What the tests establish:
//
//   * `testNoOverride`: with no guest argv set, the arguments are those `main` received, program name included.
//   * `testOverride`: a guest argv of four strings, one with a space and one empty, comes back unchanged and in order.
//   * `testCopy`: the same four strings come back after the caller has overwritten its own.
//   * `testEmpty`: a guest argv with a count of 0 gives an empty list, not the process's arguments.
//   * `testClear`: after a guest argv is set and then cleared, the arguments are those `main` received.
//
// Among what is not tested: arguments that are not ASCII; a null pointer in the guest argv, or a null array with a
// count above 0; replacing one guest argv with another; setting it from another thread; the other fields of the
// environment value; and the tools that set a guest argv. The binary is not built on Windows, so the way the process's
// own arguments are read there is not tested either.

#include "EcoSystemCoreTest.hpp"

#include "allocator/RuntimeExports.h"
#include "eco-system/Core/Core.hpp"
#include "eco-system/System/System.hpp"

#include <cstdio>
#include <string>
#include <vector>

using namespace Eco::System;

namespace {

/// A scope that ends with the guest argv cleared, whether or not one was set in it.
struct ClearGuestArgv {
    ~ClearGuestArgv() { eco_set_guest_argv(-1, nullptr); }
};

/// Returns the program arguments that the System kernel reports now: `argv` in the value of `systemEnvironmentNow`,
/// which is `( ( .. ), ( argv, startMillis ), ( .. ) )`. Allocates on the Elm heap, so it must run on the eco thread.
std::vector<std::string> kernelArgs() {
    HPointer env = systemEnvironmentNow();
    HPointer argsTime = asTuple3(env)->b.p;
    HPointer list = asTuple2(argsTime)->a.p;
    std::vector<std::string> out;
    // The cursor roots its own node but not `head`, which is safe to use because `toStdString` cannot collect.
    alloc::RootedListCursor cur(list);
    Unboxable head;
    u8 kind = 0;
    while (cur.read(head, kind)) {
        out.push_back(toStdString(head.p));
        cur.advance();
    }
    return out;
}

/// Returns `args` as a bracketed list of quoted strings, for a failure message. Quotes inside a string are not escaped.
std::string show(const std::vector<std::string>& args) {
    std::string s = "[";
    for (size_t i = 0; i < args.size(); ++i) s += (i ? ", \"" : "\"") + args[i] + "\"";
    return s + "]";
}

/// Checks that with no guest argv set the arguments equal `g_coreMainArgv`. It relies on no earlier test having left
/// one set.
void testNoOverride() {
    std::printf("system-args/SA-1 no override\n");
    initCoreRuntime();
    ClearGuestArgv clear;
    const auto got = kernelArgs();
    CHECK_MSG(got == g_coreMainArgv, show(got) + " != " + show(g_coreMainArgv));
}

/// Checks that a guest argv comes back unchanged, including an argument with a space and an empty one.
void testOverride() {
    std::printf("system-args/SA-2 override\n");
    initCoreRuntime();
    ClearGuestArgv clear;
    const char* a[] = {"guest", "a b", "", "--x"};
    eco_set_guest_argv(4, a);
    const auto got = kernelArgs();
    const std::vector<std::string> want{"guest", "a b", "", "--x"};
    CHECK_MSG(got == want, show(got));
}

/// Checks that the guest argv is a copy: the caller's strings are overwritten after the call, and the arguments are
/// still the original ones.
void testCopy() {
    std::printf("system-args/SA-3 copy\n");
    initCoreRuntime();
    ClearGuestArgv clear;
    std::string bufs[] = {"guest", "a b", "", "--x"};
    const char* a[] = {bufs[0].c_str(), bufs[1].c_str(), bufs[2].c_str(), bufs[3].c_str()};
    eco_set_guest_argv(4, a);
    for (auto& b : bufs) {
        for (auto& c : b) c = '#';
    }
    bufs[0].assign(64, '#');   // too long for its old buffer, so the string also moves to a new one
    const auto got = kernelArgs();
    const std::vector<std::string> want{"guest", "a b", "", "--x"};
    CHECK_MSG(got == want, show(got));
}

/// Checks that a guest argv with a count of 0 gives an empty list. It is still an override, so the process's own
/// arguments do not show through.
void testEmpty() {
    std::printf("system-args/SA-4 empty\n");
    initCoreRuntime();
    ClearGuestArgv clear;
    eco_set_guest_argv(0, nullptr);
    const auto got = kernelArgs();
    CHECK_MSG(got.empty(), show(got));
}

/// Checks that a count of -1 clears a guest argv, so that the arguments equal `g_coreMainArgv` again.
void testClear() {
    std::printf("system-args/SA-5 clear\n");
    initCoreRuntime();
    ClearGuestArgv clear;
    const char* a[] = {"guest", "x"};
    eco_set_guest_argv(2, a);
    eco_set_guest_argv(-1, nullptr);
    const auto got = kernelArgs();
    CHECK_MSG(got == g_coreMainArgv, show(got) + " != " + show(g_coreMainArgv));
}

}  // namespace

void runSystemArgsTests() {
    testNoOverride();
    testOverride();
    testCopy();
    testEmpty();
    testClear();
}

// Empty because the area has no child scenarios.
void registerSystemArgsScenarios() {}
