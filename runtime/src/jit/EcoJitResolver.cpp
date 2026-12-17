//===- EcoJitResolver.cpp - The lazy JIT's resolver entry -----------------===//
//
// See EcoJitResolver.h. The frame rule (HEAP_102; 08 and 15 rely on it): the
// stub and the lazy entry only jump, so on entry to the resolver the caller's
// return address is where a call leaves it (x86-64: at the stack pointer;
// arm64: in x30). The resolver's first instructions build a standard frame
// record, and its CFI describes exactly that record at every instruction
// until it is popped just before the final indirect jump. Nothing else may
// come between the caller's call and that record.
//
// Nothing on this path allocates on the Elm heap, polls a safepoint or takes
// an allocator lock (M33e): `eco_jit_resolve` only hands the request to the
// target and waits.
//
//===----------------------------------------------------------------------===//

#include "EcoJitResolver.h"

#include "allocator/ThreadLocalHeap.hpp"   // Elm::checkStackWalkHereIfMutator (HEAP_101)

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <iostream>

#if defined(_MSC_VER)
#include <intrin.h>
#endif

// x86-64 SysV (Linux, the verified target). Saves every register a C call
// can receive arguments in (rdi rsi rdx rcx r8 r9, xmm0-xmm7), and rax (the
// vector-register count of a variadic call) and r10 (the static chain), which
// eco never uses but which cost nothing to keep. r11 holds the index from the
// lazy entry. %rsp is 8 mod 16 at entry; after the frame record, eight
// pushes and 128 bytes of xmm saves it is 0 mod 16 at the call.
#if defined(__x86_64__) && defined(__ELF__)
__asm__(R"(
    .pushsection .text
    .globl  __eco_jit_resolver
    .hidden __eco_jit_resolver
    .type   __eco_jit_resolver,@function
    .p2align 4
__eco_jit_resolver:
    .cfi_startproc
    pushq   %rbp
    .cfi_def_cfa_offset 16
    .cfi_offset %rbp, -16
    movq    %rsp, %rbp
    .cfi_def_cfa_register %rbp
    pushq   %rdi
    pushq   %rsi
    pushq   %rdx
    pushq   %rcx
    pushq   %r8
    pushq   %r9
    pushq   %rax
    pushq   %r10
    subq    $128, %rsp
    movdqu  %xmm0, 0(%rsp)
    movdqu  %xmm1, 16(%rsp)
    movdqu  %xmm2, 32(%rsp)
    movdqu  %xmm3, 48(%rsp)
    movdqu  %xmm4, 64(%rsp)
    movdqu  %xmm5, 80(%rsp)
    movdqu  %xmm6, 96(%rsp)
    movdqu  %xmm7, 112(%rsp)
    movl    %r11d, %edi
    callq   eco_jit_resolve@PLT
    movq    %rax, %r11
    movdqu  0(%rsp), %xmm0
    movdqu  16(%rsp), %xmm1
    movdqu  32(%rsp), %xmm2
    movdqu  48(%rsp), %xmm3
    movdqu  64(%rsp), %xmm4
    movdqu  80(%rsp), %xmm5
    movdqu  96(%rsp), %xmm6
    movdqu  112(%rsp), %xmm7
    addq    $128, %rsp
    popq    %r10
    popq    %rax
    popq    %r9
    popq    %r8
    popq    %rcx
    popq    %rdx
    popq    %rsi
    popq    %rdi
    popq    %rbp
    .cfi_def_cfa %rsp, 8
    .cfi_restore %rbp
    jmpq    *%r11
    .cfi_endproc
    .globl  __eco_jit_resolver_end
    .hidden __eco_jit_resolver_end
__eco_jit_resolver_end:
    .size   __eco_jit_resolver, __eco_jit_resolver_end-__eco_jit_resolver
    .popsection
)");
#elif defined(__aarch64__) && defined(__APPLE__)
// arm64 Mach-O (UNVERIFIED: used on macOS only after a Mac run, M33c). The
// lazy entry leaves the index in w17 and the caller's return address in x30.
// Saves x0-x8 (x8 is the indirect result register) and q0-q7.
__asm__(R"(
    .text
    .globl  ___eco_jit_resolver
    .private_extern ___eco_jit_resolver
    .p2align 2
___eco_jit_resolver:
    .cfi_startproc
    stp     x29, x30, [sp, #-16]!
    .cfi_def_cfa_offset 16
    .cfi_offset w30, -8
    .cfi_offset w29, -16
    mov     x29, sp
    .cfi_def_cfa w29, 16
    sub     sp, sp, #208
    stp     x0, x1, [sp, #0]
    stp     x2, x3, [sp, #16]
    stp     x4, x5, [sp, #32]
    stp     x6, x7, [sp, #48]
    str     x8, [sp, #64]
    stp     q0, q1, [sp, #80]
    stp     q2, q3, [sp, #112]
    stp     q4, q5, [sp, #144]
    stp     q6, q7, [sp, #176]
    mov     w0, w17
    bl      _eco_jit_resolve
    mov     x16, x0
    ldp     q6, q7, [sp, #176]
    ldp     q4, q5, [sp, #144]
    ldp     q2, q3, [sp, #112]
    ldp     q0, q1, [sp, #80]
    ldr     x8, [sp, #64]
    ldp     x6, x7, [sp, #48]
    ldp     x4, x5, [sp, #32]
    ldp     x2, x3, [sp, #16]
    ldp     x0, x1, [sp, #0]
    add     sp, sp, #208
    ldp     x29, x30, [sp], #16
    .cfi_def_cfa sp, 0
    .cfi_restore w30
    .cfi_restore w29
    br      x16
    .cfi_endproc
    .globl  ___eco_jit_resolver_end
    .private_extern ___eco_jit_resolver_end
___eco_jit_resolver_end:
)");
#else
// No resolver on this target (Windows x86-64 has no Win64 resolver; M33c):
// the engine runs eager there, so a lazy entry is never reached.
extern "C" void __eco_jit_resolver() {
    std::fputs("eco JIT: a function was called before it was lowered, on a platform without "
               "lazy lowering\n",
               stderr);
    std::fflush(nullptr);
    std::_Exit(125);
}
extern "C" void __eco_jit_resolver_end() {}
#endif

namespace eco::jit {

namespace {

std::atomic<ResolveTarget *> gTarget{nullptr};
thread_local bool tlOnCompileThread = false;

// No engine runs: a stub was reached after the engine was torn down, or
// without one. The process cannot continue.
[[noreturn]] void fatalNoEngine(uint32_t i) {
    std::cout.flush();
    std::fflush(nullptr);
    std::fprintf(stderr, "eco JIT: function %u was called with no running engine\n", i);
    std::fflush(stderr);
    std::_Exit(125);
}

} // namespace

bool setResolveTarget(ResolveTarget *target) {
    if (!target) {
        gTarget.store(nullptr, std::memory_order_release);
        return true;
    }
    ResolveTarget *expected = nullptr;
    return gTarget.compare_exchange_strong(expected, target, std::memory_order_acq_rel);
}

ResolveTarget *currentResolveTarget() { return gTarget.load(std::memory_order_acquire); }

bool onCompileThread() { return tlOnCompileThread; }

void setOnCompileThread(bool on) { tlOnCompileThread = on; }

void serializeInstructionStream() {
#if defined(__x86_64__) || defined(_M_X64)
#if defined(_MSC_VER)
    int regs[4];
    __cpuid(regs, 0);
#else
    unsigned a = 0, b, c = 0, d;
    __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d)::"memory");
#endif
#elif defined(__aarch64__)
    __asm__ volatile("isb" ::: "memory");
#endif
}

} // namespace eco::jit

extern "C" void *eco_jit_resolve(uint32_t index) {
    eco::jit::ResolveTarget *t = eco::jit::currentResolveTarget();
    if (!t)
        eco::jit::fatalNoEngine(index);
    if (eco::jit::onCompileThread())
        t->failFromInitialiser(index);
    // HEAP_101: in check mode, step the resolver's frame with both unwinders and compare (M33e: no slot is read,
    // nothing is allocated on the Elm heap).
    Elm::checkStackWalkHereIfMutator("eco_jit_resolve");
    return t->resolve(index);
}
