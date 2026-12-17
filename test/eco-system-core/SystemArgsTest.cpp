// The guest argv override of the runtime (`eco_set_guest_argv`, runtime/src/allocator/RuntimeExports.h) as the
// System kernel sees it: `systemEnvironmentNow`'s `argv` is the override when one is set and the process's command
// line otherwise (plans/eco-run-jit-02-program-start.md, SA-1 to SA-5).
//
// The full gate runs every area in one process, so each case clears the override on the way out, also when a
// check fails.

#include "EcoSystemCoreTest.hpp"

#include "allocator/RuntimeExports.h"
#include "eco-system/Core/Core.hpp"
#include "eco-system/System/System.hpp"

#include <cstdio>
#include <string>
#include <vector>

using namespace Eco::System;

namespace {

// Clears the guest argv override when it goes out of scope.
struct ClearGuestArgv {
    ~ClearGuestArgv() { eco_set_guest_argv(-1, nullptr); }
};

// Returns the `argv` of the environment the System kernel builds, `( ( .. ), ( argv, startMillis ), ( .. ) )`.
std::vector<std::string> kernelArgs() {
    HPointer env = systemEnvironmentNow();
    HPointer argsTime = asTuple3(env)->b.p;
    HPointer list = asTuple2(argsTime)->a.p;
    std::vector<std::string> out;
    // toStdString does not allocate on the Elm heap, so the cursor's node stays current.
    alloc::RootedListCursor cur(list);
    Unboxable head;
    u8 kind = 0;
    while (cur.read(head, kind)) {
        out.push_back(toStdString(head.p));
        cur.advance();
    }
    return out;
}

// Prints `args` as a bracketed, quoted list, for a failure message.
std::string show(const std::vector<std::string>& args) {
    std::string s = "[";
    for (size_t i = 0; i < args.size(); ++i) s += (i ? ", \"" : "\"") + args[i] + "\"";
    return s + "]";
}

// SA-1: without an override the kernel returns the process's own argv, the one main received.
void testNoOverride() {
    std::printf("system-args/SA-1 no override\n");
    initCoreRuntime();
    ClearGuestArgv clear;
    const auto got = kernelArgs();
    CHECK_MSG(got == g_coreMainArgv, show(got) + " != " + show(g_coreMainArgv));
}

// SA-2: an override is returned exactly, empty strings and spaces kept.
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

// SA-3: the override is a copy; the caller's buffers can change after the call.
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
    bufs[0].assign(64, '#');   // also moves the first buffer
    const auto got = kernelArgs();
    const std::vector<std::string> want{"guest", "a b", "", "--x"};
    CHECK_MSG(got == want, show(got));
}

// SA-4: an override with no arguments gives an empty list.
void testEmpty() {
    std::printf("system-args/SA-4 empty\n");
    initCoreRuntime();
    ClearGuestArgv clear;
    eco_set_guest_argv(0, nullptr);
    const auto got = kernelArgs();
    CHECK_MSG(got.empty(), show(got));
}

// SA-5: clearing an override gives the process's own argv again.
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

void registerSystemArgsScenarios() {}
