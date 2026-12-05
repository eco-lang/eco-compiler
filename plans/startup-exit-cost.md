---
status: partial
updated: 2026-12-05
remaining: "Change 1 (lazy stack map index) is landed and verified; measure remaining startup/exit work (CAF init, heap set-up, exit stats) to decide whether further work is warranted."
---

# Plan: the compiler's start-up and exit cost

## Problem

Every `eco` command pays a fixed cost before and after its real work. On the gVisor build box,
`eco --version` took 0.53-0.80 s while a compiled Hello starts and exits in 0.02-0.03 s, so on a
warm no-op rebuild of a 4-module app (1.29 s) this fixed cost was the largest single part.

## Measurement

`perf` and `ptrace` are not available on the build box, so the cost was split with:

- an `LD_PRELOAD` shim (`~/git/eco-compiler-speed-notes/startup-exit/exittrace.c`) that timestamps
  the first write to stdout, `exit()`, and the last destructor, and totals `mmap`, `munmap`,
  `madvise` and `mprotect`;
- a harness that runs `Elm::StackMap::parse` on a binary's own `.llvm_stackmaps` section and times
  the parse and the destruction;
- the same harness and `time eco --version` on a bare-metal Linux machine (Ryzen 7 5700), against
  an eco 0.2.0~rc3 binary with a 29.7 MB section, to separate real costs from gVisor ones.

Findings for `eco --version` (fast-compile-v2 build, gVisor):

| Part | Time |
|---|---|
| Start to first stdout write | 480-560 ms |
| `exit()` to last destructor | 43-68 ms |
| All `mmap`/`munmap`/`madvise`/`mprotect` | under 1 ms |
| `ld.so` start-up (`LD_DEBUG=statistics`) | about 35 ms (108 M cycles, 42 % relocation) |

The stack map dominates. The compiler's section is 31.9 MB with 231 360 records and 1 982 802
locations. `StackMap::parse` decoded every record into an `unordered_map` whose values each own a
`std::vector` of locations, and the static map freed it all at exit:

| Host | Parse | Destroy |
|---|---|---|
| gVisor box, eco-compiler section | 375-690 ms | 100-153 ms |
| Bare metal, eco rc3 section | 85-265 ms | 26-77 ms |

So this is a real cost on real hardware, not a gVisor artefact; gVisor roughly doubles it.

## Change 1: index the stack map, decode records on demand (done)

`StackMap::parse` keeps an open-addressing table, at most half full, from return address to the
record's byte offset in the section; `findRecord` decodes the one record a stack walk asks for into
a thread-local scratch record. The section is referenced in place when it lies in a loaded segment
of the main executable and copied once otherwise (a JIT's buffer).

| Host | Parse | Destroy |
|---|---|---|
| gVisor box, harness (copying, as for a JIT buffer) | 57-108 ms (copy 31-58, index 25-28) | 2-11 ms |
| Bare metal, harness (copying) | 30-59 ms | 2-4 ms |

In `eco` itself the section is in the executable's image, so there is no copy: the index pass is
what remains.

Invariants: GC roots are found exactly as before; the property harness compares every record of
the compiler's, eco's and Hello's sections and 2 M random probes with the previous implementation,
and `test/allocator/StackMapTest.cpp` checks the same rules on random multi-blob sections (later
duplicate wins, records past every function's count dropped, never-written addresses absent). No
GC policy reads timing, so GC_DET_001 is untouched; heap and mutator counts are unchanged
(HEAP_007); the bootstrap's Stage 8c compares binaries built by the same runtime.

## Next

Re-measure `eco --version` and the bench's warm no-op with Change 1 in place, then look at what is
left of start-up (CAF initialisation in `__eco_init_globals`, heap set-up) and of exit (the GC
stats banner, which only `ECO_GC_STATS` builds print, and static destructors).
