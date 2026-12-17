// Stand-ins for JIT frames in the frame-record walk's tests (HEAP_101, plans/eco-run-jit-08-jit-frame-walk.md):
// compiled with frame pointers and WITHOUT unwind tables (test/CMakeLists.txt), each function alone in its own
// section, so the only unwind data the unwinder has for them is the FDE StackUnwindFpSupport.cpp registers with
// __register_frame, as the JIT registers its units'. `ecoFpRec` frames count as frames with a stack-map record
// (`isRecord`); `ecoFpWrapper` stands for JIT code without one.

long ecoHostKernel(long depth, long cbEvery, long x);
long ecoHostGc(long x);

// Recurses `depth` times, calling out to host code (`ecoHostKernel`, which calls back in) every `cbEvery` levels
// (0: never), and calls `ecoHostGc` at the bottom. Clobbers rbx, r13 and r14, so the frames save them, which the
// registered FDE does not describe: a frame-record step must not depend on them.
__attribute__((section("eco_fpframes"), noinline)) long ecoFpRec(long depth, long cbEvery, long x) {
    __asm__ volatile("" ::: "rbx", "r13", "r14", "memory");
    long r;
    if (depth == 0)
        r = ecoHostGc(x);
    else if (cbEvery != 0 && depth % cbEvery == 0)
        r = ecoHostKernel(depth - 1, cbEvery, x);
    else
        r = ecoFpRec(depth - 1, cbEvery, x);
    return r + 1;
}

// A JIT frame without a record between the caller and the recursion.
__attribute__((section("eco_fpwrap"), noinline)) long ecoFpWrapper(long depth, long cbEvery, long x) {
    return ecoFpRec(depth, cbEvery, x) + 1;
}
