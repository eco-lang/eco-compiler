//===- EcoJitResolver.cpp - The lazy JIT's resolver entry -----------------===//
//
// The resolver's frame has to be one that a stack walk can step through, because
// a crash report, a debugger or a check of the collector's stack walk may start
// below it. Two rules make it so.
//
// The stub and the lazy entry jump and never call, so on entry to the resolver
// the caller's return address is where the call left it: at the stack pointer on
// x86-64, in `x30` on arm64. Nothing may be added between the call and the
// resolver that moves it.
//
// The resolver's first instructions build a standard frame record, the saved
// frame pointer with the return address above it, and point the frame pointer at
// it. The CFI directives, from which the assembler makes the unwind data, say
// where the caller is found at every instruction, the final jump included. Code
// added at either end that moves the stack pointer needs its own directive.
//
// A collection must never start under this frame, since the registers saved in it
// may hold references that the collector would not find. `eco_jit_resolve` itself
// allocates nothing on the Elm heap, reaches no safepoint and takes none of the
// `Allocator`'s locks. `ResolveTarget` states what a target must keep to.
//
//===----------------------------------------------------------------------===//

#include "EcoJitResolver.h"

#include "allocator/ThreadLocalHeap.hpp"   // Elm::checkStackWalkHereIfMutator

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <iostream>

#if defined(_MSC_VER)
#include <intrin.h>
#endif

// The x86-64 form, for the System V calling convention. It saves the registers
// that can carry arguments (rdi, rsi, rdx, rcx, r8, r9 and xmm0-xmm7, which are
// the low 128 bits of the vector registers), and also rax, whose low byte is an
// upper bound on the number of vector registers used by a variadic call, and r10,
// the static chain. r11 brings the index in, and carries the body's address to
// the final jump.
//
// The convention wants rsp to be a multiple of 16 at a call, so it is 8 more than
// one at entry. Pushing rbp makes it a multiple again, and the 64 bytes of pushes
// and 128 bytes of vector registers that follow keep it one.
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
// The arm64 Mach-O form, which is UNVERIFIED. The index comes in w17 and the
// caller's return address in x30. It saves x0-x7 and q0-q7, which can carry
// arguments, and x8, which holds the address for an indirect result. They take
// 200 bytes, and 8 more are left unused so that sp stays a multiple of 16. The
// body's address leaves in x16. C names have one more leading underscore in
// Mach-O.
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
// Any other target, Windows among them, has no resolver. A program can still run
// if every function's slot points at its body before the function is called.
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

/// The process's resolve target, or null if none is set. Not owned:
/// `setResolveTarget` says how long it must live.
std::atomic<ResolveTarget *> gTarget{nullptr};
/// Whether the current thread is marked as a compile thread.
thread_local bool tlOnCompileThread = false;

/// Ends the process with status 125, after a message on stderr that function `i`
/// was called while no resolve target was set. Flushes `std::cout` and the C
/// streams first, because `_Exit` does not, so that output the program has already
/// written is not lost.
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
    // Does nothing outside check mode. A collection never meets the resolver's frame, so check mode has to test here
    // that a walk can step through it.
    Elm::checkStackWalkHereIfMutator("eco_jit_resolve");
    return t->resolve(index);
}
