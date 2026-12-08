// The host frame with no unwind information of plans/native-port-values.md step 8 ("The transition frame, with host
// frames that have no unwind information"): `eco_test_no_cfi_thunk(payload, user)` is an assembly function with no
// CFI that calls `eco_test_no_cfi_target(payload, user)`. A stack walk that tries to unwind through it stops there,
// so a collection inside a direct build made below it would miss every Elm frame further down unless the walk
// starts at the runtime's transition frame (HEAP_096). The JIT harness subscribes it to `directNoCfiOut`
// (PortDirectBuildNoCfiTest); with ECO_TEST_NO_HOST_BOUNDARY=1 (the negative control) the walk starts at the
// collector's own frame instead, and the test must fail.

#include "DirectHarness.hpp"

extern "C" void eco_test_no_cfi_target(const eco_value* payload, void* /*user*/) {
    directharness::directBuild(payload, "directNoCfiIn");
}

#if defined(__x86_64__) && defined(__linux__)
// No .cfi_* directives: the unwinder finds no FDE for this function. The push keeps the stack 16-byte aligned at the
// call, as the ABI requires.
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
extern "C" void eco_test_no_cfi_thunk(const eco_value* payload, void* user);
#else
// Elsewhere a plain function: the test still runs, without the missing unwind information.
extern "C" void eco_test_no_cfi_thunk(const eco_value* payload, void* user) { eco_test_no_cfi_target(payload, user); }
#endif

// Subscribes the thunk; called by the JIT harness's installPortEchoBounce.
void ecoTestInstallNoCfiHost() {
    eco_port_subscribe_value(eco_port_get("directNoCfiOut"), eco_test_no_cfi_thunk, nullptr, nullptr);
}
