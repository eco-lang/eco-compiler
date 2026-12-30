// A host function that a program calls through a port may be compiled without unwind information, the tables that tell
// a stack walk how to get from a frame to its caller. The garbage collector finds the roots in compiled Elm frames by
// such a walk, and a collection can start inside a host function, in a call of a direct builder. This file is a host
// with, on Linux x86-64, a frame of that kind, for the end-to-end test `PortDirectBuildNoCfiTest`.
//
// The host listens on the outgoing port directNoCfiOut and answers on directNoCfiIn, with the payload and the answer
// that `DirectHarness.hpp` gives for directOut and directIn. The runtime calls `eco_test_no_cfi_thunk`, which on Linux
// x86-64 is assembly with no unwind information, and that calls `eco_test_no_cfi_target`, which builds the answer. The
// test sets the environment variable `ECO_TEST_DIRECT_COLLECT` to a positive number, which makes the runtime force
// collections during the build.
//
// A collection during a delivery does not depend on the host's unwind information: the walk starts at the runtime
// function that called the host, and so leaves the host's frames out. With `ECO_TEST_NO_HOST_BOUNDARY=1` it starts at
// the collector's own frame instead. On Linux x86-64 it then meets the thunk, which it cannot step past. The Elm frames
// beyond are then not read, and a walk that was told how far it must get (`ThreadLocalHeap::setStackWalkFloor`) aborts
// the process.
//
// The test checks the answers and the program's own data, not where the walk started or which frames it covered. Ports
// are delivered from the runtime's event loop, where no compiled Elm frame is known to hold a root that only the walk
// would find. So correct output alone does not show that the walk has to start where it does.

#include "DirectHarness.hpp"

/// Answers `payload`, a record of the shape directOut takes, on the port directNoCfiIn, as `directharness::directBuild`
/// does. Must be called inside the delivery of `payload`.
extern "C" void eco_test_no_cfi_target(const eco_value* payload, void* /*user*/) {
    directharness::directBuild(payload, "directNoCfiIn");
}

#if defined(__x86_64__) && defined(__linux__)
// There are no `.cfi_*` directives, on purpose: they are what would give this function unwind information. The
// arguments are still in their registers at the call, so they are passed on unchanged. The push also makes the stack
// 16-byte aligned at the call, as the ABI requires.
asm(R"(
    .text
    .globl eco_test_no_cfi_thunk
    .type eco_test_no_cfi_thunk, @function
eco_test_no_cfi_thunk:
    push %rbp
    mov %rsp, %rbp
    call eco_test_no_cfi_target
    pop %rbp
    ret
    .size eco_test_no_cfi_thunk, . - eco_test_no_cfi_thunk
)");
/// Calls `eco_test_no_cfi_target` with the same arguments, from a frame with no unwind information. It is an
/// `eco_value_callback`.
extern "C" void eco_test_no_cfi_thunk(const eco_value* payload, void* user);
#else
/// Calls `eco_test_no_cfi_target` with the same arguments. It is an `eco_value_callback`.
///
/// This is an ordinary function, and nothing here removes its unwind information. So where it is used, the test cannot
/// be relied on to cover a host frame without any.
extern "C" void eco_test_no_cfi_thunk(const eco_value* payload, void* user) { eco_test_no_cfi_target(payload, user); }
#endif

void ecoTestInstallNoCfiHost() {
    eco_port_subscribe_value(eco_port_get("directNoCfiOut"), eco_test_no_cfi_thunk, nullptr, nullptr);
}
