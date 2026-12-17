// Stand-ins for host frames in the frame-record walk's tests (HEAP_101, plans/eco-run-jit-08-jit-frame-walk.md):
// compiled without frame pointers and with asynchronous unwind tables (test/CMakeLists.txt), like a kernel or
// runtime function that a JIT frame calls. Each puts garbage in rbp (and other callee-saved registers) before it
// calls on, so a walk that followed rbp through them would go wrong.

long ecoFpRec(long depth, long cbEvery, long x);
long ecoTestWalkHere(long x);
void ecoTestThrow(void);

// A kernel that calls back into JIT code (`ecoFpRec`), or, when `x` is -1, throws a C++ exception through the JIT
// frames below it (`ecoTestThrow`).
__attribute__((noinline)) long ecoHostKernel(long depth, long cbEvery, long x) {
    __asm__ volatile("movabsq $0x5a5a5a5a5a5a5a5a, %%rbp\n\t"
                     "movabsq $0x5b5b5b5b5b5b5b5b, %%rbx\n\t"
                     "movabsq $0x5c5c5c5c5c5c5c5c, %%r14"
                     ::: "rbp", "rbx", "r14", "memory");
    if (x == -1)
        ecoTestThrow();
    return ecoFpRec(depth, cbEvery, x) + 1;
}

// The collection: walks the stack from here (the test's `ecoTestWalkHere`).
__attribute__((noinline)) long ecoHostGc(long x) {
    __asm__ volatile("movabsq $0x5d5d5d5d5d5d5d5d, %%rbp\n\t"
                     "movabsq $0x5e5e5e5e5e5e5e5e, %%r14"
                     ::: "rbp", "r14", "memory");
    return ecoTestWalkHere(x) + 1;
}

// A host-only recursion of `depth` frames, walking at the bottom: the host-frame cost of the benchmark.
__attribute__((noinline)) long ecoHostRec(long depth) {
    __asm__ volatile("" ::: "rbx", "memory");
    if (depth == 0)
        return ecoTestWalkHere(-2) + 1;
    return ecoHostRec(depth - 1) + 1;
}
