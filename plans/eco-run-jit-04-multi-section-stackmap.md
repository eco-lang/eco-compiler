---
status: partial
updated: 2026-12-16
remaining: "the full gate (full, run-aot-e2e, stress) on the user's go; compiler rows and V1 not evaluated (no bootstrap MLIR); two benchmark thresholds missed (single-section arm 5 parse_us 6.2 > 5, --sections 0 hit_ns +80 > +60), diagnosed in As built, for the master's ruling"
---

# `eco run` JIT 04: a stack map of several sections

Part of the series indexed in `plans/eco-run-jit.md`. Rulings applied: `MASTER-DECISIONS.md` M1
(invariant id HEAP_100, row name `StackMapSections`), M2 (the API below), M3 (overlapping and
interleaved spans must give correct answers), M29 (a plan places requirements only on plans that
land after it), and the lazy-round contract (`CONTRACT-LAZY.md`): M33b as replaced by M34 (order
**01, 02, 03, 04, 05, 06, 07, 08, ...**: this plan lands after 01, 02 and 03 and before 05), M33e
(no collection while the mutator is in the resolver), M33f (publish order of a unit; 05 Design 9
does it as: object linked and relocated with its unwind data registered, then this plan's
`addSection`, then the tooling events, then the slot stores, so contract item 1 below allows
unwind registration first), M33i (data is never lazy), M34 (speculative lowering, plan 06, never
adds a section: only links do), M35 (reconciliation round: the writer lock is a plain leaf lock).

**Reconciliation round (2026-12-15).** Aligned with the revised 05
(`plans/eco-run-jit-05-lazy-engine.md`): contract item 1 takes 05's wording (unwind registration
may precede `addSection`); the calls 05 makes are listed with their sites ("What 05 calls");
teardown is one `removeSections` in `~EcoJIT`; adds are serialised by 05's link lock; 06 changes
nothing here; open question 1 is closed (M35: plain leaf lock).

**Changes in the lazy rewrite.** The lazy engine (05) adds one section per lazy unit over the whole
run, thousands for a large program, from compile threads while the mutator is parked in the
resolver, and never removes one while the program runs. The first draft rebuilt the whole snapshot
(copy, sort and sweep of every section) on every change: its spike in this round measured 1.3 s of
adds and a 2.4 ms rebuild at the first walk after each change for 20,000 sections, 25 s and 12 ms
for 65,646 (Runs, "Scale spike"). This version indexes a section when it is added, on the adding
thread, keeps every snapshot in two levels (a large shared `base` and a small `recent` level rebuilt
per add, merged into `base` every 256 adds), sizes each section's table by its own record count (the
1024-slot floor cost 16 KB per section), and adds a batch `removeSections` for engine teardown. The
publication protocol (snapshots, pins, the `entering` window, the grace step) is unchanged.

## Goal

`Elm::StackMap` (the table the collector uses to find GC roots in compiled frames) holds a **set of
stack map sections** instead of one. The lazy JIT (05) adds each unit's section with
`StackMap::addSection` when the unit is linked, before any of its code can be reached (M33f). A JIT
host that frees code (`EcoRunner` destroying an engine after a test program) removes the sections
first with `StackMap::removeSections`. A stack walk looks every frame up over the union of the
sections.

When this plan is done:

- `addSection`, `removeSection` and `removeSections` exist, are safe to call from any thread while
  the mutator runs or collects, and report bad input (a malformed section, the same bytes added
  twice) to the caller.
- **Scale.** Adding the n-th section costs O(log n) on average and O(n) at most once per 256 adds
  (a linear merge); a walk's `lookup()` costs the same for any n and builds nothing; a frame costs
  one binary search of log2(n) steps plus one probe. Memory is a few hundred bytes per section plus
  its table. Measured: 20,000 sections added in 75 ms in all (3.7 µs mean, 0.79 ms worst), 803 bytes
  each at 11.6 records per section, 187-195 ns per frame with a record against 83-90 ns with one
  section (Design, "Cost as a function of the section count").
- Lookups are correct whatever the layout of the sections' code: disjoint, overlapping or
  interleaved spans. The only fatal condition is one return address that has a record in two
  sections.
- A section given to `parse`/`parseInPlace` (native executables, embedded programs) is still indexed
  lazily, at most once, by the first stack walk (HEAP_098 kept); with one such section the per-frame
  cost of a walk is today's. A section given to `addSection` is indexed by `addSection` itself, on
  the calling thread (a compile thread of the JIT), so no collection pause ever indexes JIT code.
- `removeSection(s)` waits only for stack walks that can still see a removed section.
- `parse` and `parseInPlace` keep their meaning (replace everything with one section, read nothing
  but the first header), so their callers do not change.
- Unit tests (death tests and scale tests with 20,000 sections added from 8 threads included), a
  concurrency test, a ThreadSanitizer run and a benchmark cover it; invariant HEAP_100
  (`StackMapSections`) records the rules.

**Non-goals.** No change to `EcoJIT`, `EcoRunner`, `eco::runProgram`'s hooks or any JIT host:
sub-plan 05 makes the JIT call `addSection` per unit. No change to the stack walk itself
(`ThreadLocalHeap.cpp`), the unwinder, the stack map format, or code generation. No reclamation
policy for JIT code (units are never freed while a program runs, M33f).

## Depends on / provides

**Depends on:** nothing in code (index Part 4: "depends on: none"). Runtime only. It is implemented
after 01, 02 and 03 (M33b, M34), so the tree it starts from has their changes. One matters here and is
not edited by this plan: 02 moved the `parse`/`parseInPlace` calls into
`eco::ProgramHooks::installStackMap` hook bodies (`plans/eco-run-jit-02-program-start.md`, D6 and
its hook table: native executables and embedded programs `parseInPlace`, `EcoRunner` and `ecoc`
`parse` the JIT's bytes). `eco-run` (07) does not exist yet: it lands after 05 on 05's engine and
never parses (02's hook table: its `installStackMap` is the engine's ready check). No earlier plan
edits `StackMap.{hpp,cpp}`, the walk in `ThreadLocalHeap.cpp`, `test/allocator/StackMapTest.cpp` or
`benchmarks/stackmap-bench.cpp` (grep of plans 01, 02 and 03, 2026-12-15).

**Provides** (index 3.5, "multi-section stack map", owner 04; M2), in
`runtime/src/allocator/StackMap.hpp`, namespace `Elm`, linked into every runtime archive that has
`StackMap.cpp` today (`EcoRuntimeStatic` and the others built from `runtime/src/allocator/*.cpp`):

```cpp
class StackMap {
public:
    using SectionId = uint64_t;                 // 0 is never an id; ids are never reused
    enum class Ownership : uint8_t { Copy, Borrow };

    SectionId addSection(const uint8_t* data, size_t size, Ownership ownership,
                         uint64_t loadBase = 0, std::string* error = nullptr);
    bool removeSection(SectionId id);
    size_t removeSections(const SectionId* ids, size_t count);   // new in the lazy rewrite
    size_t numSections() const;
    bool verifySections(std::string* error = nullptr) const;
    // unchanged: parse, parseInPlace, lookup, findRecord, hasRecords, numRecords, numFunctions
};
```

`removeSections` removes every listed id that is live in one publication and one wait, and returns
how many it removed; unknown ids are skipped. `removeSection(id)` is `removeSections(&id, 1) == 1`.
It exists because removing n sections one at a time costs O(n^2) (each removal rebuilds the level
that held the section), and an engine with thousands of units removes all of them at teardown.

**The contract a JIT host (sub-plans 05, 11, 13; any later JIT) must keep** (HEAP_100):

1. Call `addSection` for a unit's stack map section, with the bytes **after relocation**, after the
   object is linked and relocated and before any code of it is reachable, that is before any slot
   of its functions is stored (M33f). Unwind registration may come first (05 Design 9 registers
   the FDEs inside the link and adds the section right after it; no thread can tell the order,
   because nothing points into the unit yet). Keep the returned id per unit (M2). An object with no
   stack map section (05's data unit, M33i; the stub block is bytes and is never linked) adds
   nothing; one whose section has no record may be added and takes part in no lookup.
2. Pass `Ownership::Borrow` only for bytes that stay valid and unchanged until the section is removed
   (the JIT's loaded section memory in the code slab qualifies). Otherwise pass `Ownership::Copy`.
3. Call `removeSection(s)` before the memory is freed, only when no frame of that code is on any
   thread's stack and the code can never be entered again, and never from a thread that holds a
   `StackMapLookup` (that aborts, it does not hang). Free borrowed bytes only after it returns. A
   host that frees many units at once (an engine's teardown) uses one `removeSections` call. A
   link that fails and gives its memory back (an ORC `ResourceTracker` removed; under JITLink a
   finalised range returns to the memory manager's free list and may hold a later object) must not
   have a live section in that memory: 05 adds the section only after the link succeeded, so a
   tracker it removes never has one. A unit that fails after its section was added (05's ledger
   or an initialiser) keeps the section and its memory, unreachable, until teardown: legal.
4. Never replace the set once sections were added: no `parse`/`parseInPlace` afterwards. When this
   plan lands, `EcoRunner` and `ecoc` still call `parse` from their `installStackMap` hook lambdas
   (02 D6), which is correct while they add no section. **Requirement on 05** (lands after this
   plan): every JIT host 05 moves onto its engine (`EcoRunner`, `ecoc -emit=jit`) stops calling
   `parse`; its `installStackMap` hook returns `LinkedProgram::stackMapsComplete()` (05 Design 16;
   02's hook table says the same), and 05's step 14 deletes the `parse` calls with the IR path.
   **Requirement on 07:** `eco-run`'s `installStackMap` never parses (02's hook table).
5. `addSection` may be called from any thread, several at once. It never waits for the mutator: the
   writer lock is never taken by a stack walk, and its grace step waits only for a `lookup()` that is
   between two of its own instructions (Design, "Publishing"). So a compile thread may add a section
   while the mutator is parked in the resolver (M33e) without any risk of waiting on it. (05
   serialises its links, so one engine adds from one compile thread at a time; the map does not
   rely on it.)

**What 05 calls, and where** (05 Design 9, 11, 12; checked against 05's text of 2026-12-15):

| call | site in 05 | thread, moment |
|---|---|---|
| `addSection(bytes, size, Ownership::Borrow, 0, &error)` | `EcoJIT::linkObject` step 3, from the memory manager's record of the object's `.llvm_stackmaps` (`__llvm_stackmaps` on Mach-O) in slab memory; no section, no call | a compile thread holding the engine's `linkMutex_`; before `loadProgram` returns, or while the mutator is parked |
| `numSections()` | `EcoJIT::stackMapSectionCount()` (`ecoc -emit=jit` prints `Stack map: <k> sections`) | any thread |
| `verifySections(&error)` | `LazyEngine::stackMapsComplete()`, 02's `installStackMap` hook, before `initGlobals` | the mutator, once |
| `removeSections(ids, n)` | `~EcoJIT`, once, with every id the engine added, before the slab is freed | the host thread, after `~LazyEngine` joined the compile threads and the program ended |

05's "Depends on" table names `removeSection`; the call it needs at teardown is `removeSections`
(one call, item 3). `removeSection` stays available for a single unit.

**Not required for correctness, but for speed (M3):** 05 loads each unit as one block in the code
slab (`ReserveAlloc=true`, M19), and 11 relies on JITLink's one allocation per graph. Then spans do
not overlap and every frame costs one probe. Correctness never depends on it.

## Current state (verified 2026-12-15)

Line numbers are of today's tree, before 01, 02 and 03 land. Of the files cited, 02 rewrites the
callers (`eco_entry.cpp`, `eco_embed.cpp`, `EcoRunner.cpp`, `ecoc.cpp`) and 03 edits
`EcoJIT.{h,cpp}`; this plan edits none of those, so their line numbers below are descriptive only.
Every line this plan's steps edit is in a file no earlier plan touches (`StackMap.{hpp,cpp}`,
`StackMapTest.cpp`, `stackmap-bench.cpp`), plus one comment in `ThreadLocalHeap.cpp` located by its
text.

**The component.** `runtime/src/allocator/StackMap.{hpp,cpp}` (267 + 425 lines).

- One section only: members `owned_`, `data_`, `size_`, `load_base_`, `lazy_`
  (`StackMap.hpp:255-259`). `parse` copies the bytes (`StackMap.cpp:211-220`), `parseInPlace`
  borrows them (`StackMap.cpp:222-230`). Both first call `reset`, which drops the previous section
  and its index (`StackMap.cpp:202-209`), and both check only the first header: `size >= 16`,
  version byte 3 (`StackMap.cpp:213`, `224`). A failed parse leaves the map empty
  (`StackMap.hpp:206-207`).
- `loadBase` is added to every function address (`StackMap.cpp:270`). Every caller passes 0
  (`eco_entry.cpp:73`, `eco_embed.cpp:115`, `EcoRunner.cpp:278`, `ecoc.cpp:456`).
- The index is lazy. `Lazy` holds an `std::atomic<bool> ready`, an `std::once_flag` and the
  `StackMapIndex` (`StackMap.cpp:193-197`); `Lazy` is a private nested type
  (`StackMap.hpp:247`). `lookup()` takes one acquire load once the index is built, and otherwise
  builds it under `call_once` (`StackMap.cpp:373-391`). A parse makes a new `Lazy`, because a
  `once_flag` cannot be reset (`StackMap.cpp:191-192`).
- `buildIndex` (`StackMap.cpp:232-371`, its `ECO_GC_DEBUG` summary at `:338-370` inside it) is a
  private member. It starts from an empty index because `call_once` re-runs it after an exception
  such as `std::bad_alloc` from the slot table (`StackMap.cpp:233-235`). It reads blobs one after
  another, each 8-byte aligned, and stops at a version byte that is not 3 or at fewer than 16
  remaining bytes. Function entries are blob-local; each owns the next `recordCount` records;
  records beyond the entries' counts are dropped; the constant pool is skipped (`ConstantIndex` is
  never a root, `StackMap.cpp:276-277`); the later of two records at one return address wins
  (`StackMap.cpp:170-187`). Bounds are checked only by `assert` (`StackMap.cpp:16-18`,
  `StackMap.hpp:228-229`).
- **The table has a floor of 1024 slots.** `reserveFor` (`StackMap.cpp:149-166`) starts its
  capacity at 1024 (`:152`) and doubles until the records fit at most half full. A slot is 16 bytes,
  so every table takes at least 16 KB. With one section per executable this is noise; with one
  section per lazy unit (a few records each) it is most of the memory (Runs, "Scale spike": 16.7 KB
  per section with the floor, 803 bytes with a floor of 8 slots, at 11.6 records per section).
- `ECO_GC_DEBUG` builds (the `dev` preset) print the first 20 records through a function-`static`
  counter (`StackMap.cpp:311-331`) and build `StackMapRecordRef(data_ + recordOffset)` there, whose
  constructor is private to `StackMapLookup` and `StackMap` (`StackMap.hpp:116-118`).
- `StackMapIndex` (`StackMap.hpp:148-160`): open addressing, power-of-two slots of 16 bytes, at most
  half full, plus `lo`/`hi` (the span of indexed return addresses), `records`, `functions`.
- `StackMapLookup` (`StackMap.hpp:167-180`) is two pointers (index, section bytes). `find`
  (`StackMap.cpp:403-416`) rejects an address outside `[lo, hi)` and then probes.
  `StackMapRecordRef` (`StackMap.hpp:72-142`) is a view of a record in the section. Both are "valid
  until the next parse or the map's destruction" (`StackMap.hpp:67`, `164-165`), and `lookup()`
  "writes nothing" (`StackMap.hpp:165`; HEAP_098).
- Thread-safety today (`StackMap.hpp:186-189`): `parse`/`parseInPlace` must not run while any other
  thread uses the map; `lookup()` and the counters may run on several threads at once.
- `globalStackMap()` returns a file-static instance `g_stackMap` (`StackMap.cpp:418-423`) with a
  defaulted constructor, so it has no dynamic initialiser and owns no heap memory until a parse.

**History and the numbers it protects** (`plans/lazy-stackmap-index.md`, "Runs", 2026-12-11, on
the compiler's own 34.8 MB section, 231,702 records):

| measure | eager parser (before) | lazy index (today) |
|---|---|---|
| `eco --version` wall, median of 20 | 124.5 ms | 11.4 ms |
| `eco --version` max RSS | 114,648 kB | 34,100 kB |
| `parse` / `parseInPlace` | 82,340 µs | 1.1 µs |
| first query (index build) | 0.4 µs | 15,948 µs (moved to the first GC) |
| hit (lookup plus reading every location) | 171.6 ns | 80.5 ns |
| miss | 27.7 ns | 18.8 ns |

The tool is `benchmarks/stackmap-bench.cpp` (366 lines; `BENCH_API` 0, 1, 2, 4;
`--verify`, `--threads N`, `--passes K`; built by hand with `clang++`, its header lines 16-20).

**Users.** The `parse`/`parseInPlace` sites, today and after sub-plan 02 (which lands before this
plan):

| site | call | today | after 02 |
|---|---|---|---|
| native executables | `parseInPlace` on the executable's own section | `eco_entry.cpp:69-87` `initStackMapFromSelf` | the same function, now the `installStackMap` hook (02, D6), called by `eco::runProgram` in `runtime/src/platform/ProgramStart.cpp` |
| embedded programs | `parseInPlace` on the module holding `eco_main` | `eco_embed.cpp:110-122` | the same function as the `installStackMap` hook |
| `EcoRunner` | `parse` of `EcoJIT::getStackMapData()` | `EcoRunner.cpp:272-282` | the `installStackMap` hook lambda, before globals |
| `ecoc -emit=jit` | `parse` of the same | `ecoc.cpp:450-458` | the `installStackMap` hook lambda |

When this plan starts,
`grep -rn --include='*.cpp' --include='*.hpp' 'parseInPlace(\|globalStackMap().parse(' runtime/src`
lists exactly these four sites, plus the declaration and definition of `parseInPlace`
(`StackMap.hpp:214`, `StackMap.cpp:222`); checked on today's tree, 2026-12-15 (a stray
`runtime/src/embed/eco_embed.cpp.orig` is excluded by `--include`). If it lists another, add it to
this table before step 1: it is a caller the "parse replaces everything" rule must hold for.

The one reader is `ThreadLocalHeap.cpp:1468-1537` `collectStackRootsFromStackMap`: `lookup()` once
(`:1472`), `find` per frame (`:1505`).

- No other `lookup`, `findRecord` or `StackMapLookup` use exists outside StackMap's own files, its
  test and the benchmark (grep of `runtime/`, the four kernel trees, `test/`, `benchmarks/`,
  2026-12-14). The walk is called from `minorGC` (`ThreadLocalHeap.cpp:847`, call at `:861`),
  `majorGC` (`:919`, call at `:964`) and `startMarkCycle` (`:1176`, call at `:1185`). It captures
  the context of its own frame (`:1497`) or starts at the host transition frame (`:1498`, HEAP_096),
  so it only walks the calling thread's own stack: **only a mutator ever calls `lookup()`, inside
  its own GC pause.** GC helper threads, mark gangs and background markers never read the stack map
  (`test/tla/M1-snapshot-mark/AUDIT.md:955-966`).
- **The JIT today.** `EcoJIT::StackMapListener::notifyObjectLoaded` copies each loaded object's
  `.llvm_stackmaps` / `__llvm_stackmaps` into one `StackMapData`, **replacing** the previous bytes
  (`EcoJIT.cpp:242-270`; `EcoJIT.h:63-70`). The bytes are read from loaded memory; if the section has
  no load address, the unrelocated file bytes are used instead (`EcoJIT.cpp:213-238`). Each object
  gets its own `EcoSectionMemoryManager` (`EcoJIT.cpp:392-401`), a plain
  `llvm::SectionMemoryManager` built with the default constructor (`EcoJIT.cpp:146`, `:400`), so
  `ReserveAlloc` is false (`SectionMemoryManager.h:110-117`) and each code section is allocated on
  its own. AOT objects are emitted with `targetOpts.FunctionSections = true`
  (`runtime/src/codegen/EcoBackend.cpp:973`): one `.text.*` section per function. **So one object's
  code is not guaranteed to be one contiguous range, and two objects' spans can interleave** unless
  the memory manager reserves one block per object (05's slab, M19).
- **Shared libraries do not need several sections today.** An embedding process runs one eco
  program (`eco_embed.cpp:125-126`), whose stack map is the section of the module holding
  `eco_main`. No runtime or kernel archive carries a stack map section: `readelf -S` over the 64
  archives under `build/` outside the compiler's own build finds no `.llvm_stackmaps` (2026-12-14).
  So a JIT host, which links only those, has no section of its own.
- **How many sections the lazy engine adds.** One per lazy unit that is lowered (contract 3.3: a
  function plus the callees certain to run with it, up to `ECO_JIT_UNIT_MAX_OPS`), plus none for the
  data unit, which holds no statepoint, and none for the stub block, which 05 writes as bytes and
  never links. 05 measured 6,524 units for Bench's 8,129 functions at its provisional cap
  (`plans/eco-run-jit-05-lazy-engine.md`, Current state 7); the compiler's count is not known here;
  its range is. The compiler binary of 2026-12-12 (`eco-compiler-boot-2`,
  34,812,592-byte section) has **67,646 functions** and **231,702 records** in 96 blobs (one per
  EcoSplit partition; every function address 0, a PIE). A run that lowers most of it adds between
  a few thousand sections (large units) and about 67,000 (10's smallest-unit leg, nearly one function
  per unit); `--eager` adds every unit before `main`. This plan is sized and tested for 20,000 and
  measured at 65,646. Counted with
  `/tmp/claude-1000/s/431616078055/scratchpad/jit-series/07/count_blobs.py` and the scale spike.

**Tests.** `test/allocator/StackMapTest.cpp` (539 lines): 14 unit tests and one property test
(`registerStackMapTests`, `:518-539`), suite `StackMap` of `build/test/test`
(`test/main.cpp:1342-1344`, `test/CMakeLists.txt:160`). `SectionBuilder` (`:67-138`) writes v3 blobs
byte by byte; `expectedRecords` (`:146-162`) is an independent model of the indexing rules;
`testConcurrentFirstLookup` is at `:436-467`. A fork-based death-test helper exists in another file,
`runDeathChild` (`test/platform/PlatformServicesTest.cpp:405-425`: fork, core limit 0, stderr to a
pipe, `waitpid`), and is not shared.

**TLA+ and the canary.** No model covers the stack walk or the stack map: M1 abstracts every root
kind, stack slots included, as `root[r]` read once in the t0 pause (`M1-snapshot-mark/MAPPING.md:19`,
`:68`). `StackMap.cpp` has a census pin, model M1 (`test/tla/manifest.txt:206`), whose census text is
the `<mutex>` include, the `std::atomic<bool> ready` and its two memory orders
(`test/tla/census/runtime__src__allocator__StackMap.cpp.txt`). The census regex
(`test/scripts/check-tla-manifest.sh:75`) matches `std::atomic`, `memory_order`, `fetch_add`,
`fetch_sub`, `mutex`, `lock_guard`, `std::thread` and others; rule 5 requires a census pin for every
file under `runtime/src/allocator/` with such a line (`:365-375`); only `//` comments are stripped
(`:116-123`).

**Fork.** HEAP_007: "the runtime itself never forks"; for embedders that fork, "in the child every
runtime lock is free (GCFork re-creates it)". `GCFork.hpp:23-37` lists the lock layers (gangs,
allocator, census, helper pool), whose order TLA+ model M7's `LockOrder` checks.

**LLVM.** `JITEventListener::notifyFreeingObject` is "called just before the memory associated with
a previously emitted object is released" (`/opt/llvm-mlir/include/llvm/ExecutionEngine/
JITEventListener.h:60-62`). The same header says of `notifyObjectLoaded` that "section memory will
not have been relocated yet" (`:48-50`), while `EcoJIT.cpp:219-221` relies on relocated bytes there.
The eager draft of 05 settled this by a spike (in this LLVM the ORC RTDyld layer's
`notifyObjectLoaded` sees relocated stack-map bytes; the header comment is stale). The revised 05
no longer reads the bytes in a listener at all: its memory manager records each section's address
and size, and `EcoJIT::linkObject` adds the section after the lookup that drives the link has
returned, so relocations are applied (05 Design 9, "The engine's own order"). Nothing in this
plan depends on either: `addSection` takes whatever bytes it is given (contract item 1 says
"after relocation").

## Design

### Terms

- **Section**: the bytes of one `__LLVM_StackMaps` section: one or more v3 blobs. For the lazy JIT,
  one unit's object.
- **Span** of a section: `[lo, hi)`, the lowest and one past the highest return address its records
  give, known once the section is indexed (`StackMapIndex::lo/hi`). A section without records has
  no span and takes part in no lookup.
- **Cluster**: a maximal group of sections of one level whose spans overlap, directly or through a
  chain of others. Clusters are disjoint and are sorted by their own span. A cluster of one section
  is the normal case.
- **Level**: an immutable, searchable set of indexed sections: their entries sorted by span start,
  swept into clusters.
- **Snapshot**: an immutable description of the sections the map holds at one moment: either one
  lazily indexed section (the `parse` path) or two levels, `base` and `recent` (the `addSection`
  path). Every change publishes a new snapshot; consecutive snapshots share their unchanged `base`.
  A walk uses the one snapshot it pinned when it called `lookup()`.
- **Pin**: a snapshot's count of live `StackMapLookup`s that use it.
- **Duplicate**: one return address that has a record in two sections. It is the only fatal
  condition: the frame's roots would be ambiguous.

### Types and where they live

`StackMap.hpp` forward-declares the implementation types in a detail namespace; `StackMap.cpp`
defines them. Helpers that need private access (to `StackMapRecordRef`'s constructor, or to
`StackMap`'s state) are **private static member functions of `StackMap` or `StackMapLookup`**;
both are already friends of `StackMapRecordRef` (`StackMap.hpp:116-117`), and `StackMap` is a
friend of `StackMapLookup`. No free function in the `.cpp` constructs a `StackMapRecordRef`.

```cpp
// StackMap.hpp, before StackMapLookup. Not part of the API.
namespace stackmap_detail {
struct Section;
struct Cluster { uint64_t hi; uint32_t first; uint32_t count; };   // complete: the lookup reads it
struct Level;
struct Snapshot;
struct State;
}
```

`Cluster` is complete in the header (three plain fields) because `StackMapLookup::find` reads it.

```cpp
// StackMap.cpp
namespace Elm::stackmap_detail {

struct Section {                              // never changed after add, except its lazy index
    StackMap::SectionId id = 0;
    std::vector<uint8_t> owned;               // the copy (Ownership::Copy); empty when borrowed
    const uint8_t* data = nullptr;            // owned.data() or the borrowed bytes
    const uint8_t* callerData = nullptr;      // the pointer the caller passed (duplicate-add check)
    size_t size = 0;
    uint64_t loadBase = 0;
    std::atomic<bool> ready{false};           // the index, as Lazy today (HEAP_098)
    std::once_flag once;
    StackMapIndex index;
};

struct Level {                                // immutable once published
    std::vector<std::shared_ptr<Section>> sections;    // ascending id
    std::vector<StackMapLookup::Entry> entries;        // sections with records, by (lo, id)
    std::vector<uint64_t> starts;                      // each cluster's lo, ascending
    std::vector<Cluster> clusters;
    uint64_t lo = ~uint64_t(0), hi = 0;                // union span of the level
    size_t records = 0, functions = 0;
};

struct Snapshot {
    // Exactly one of the two forms. The parse form: `single` is the one section, indexed at the
    // first lookup (HEAP_098). The add form: `single` is null; every section of `base` and `recent`
    // was indexed by addSection before it was published.
    std::shared_ptr<Section> single;
    std::shared_ptr<const Level> base;                 // shared with the previous snapshot
    std::shared_ptr<const Level> recent;               // at most kRecentMax sections
    std::atomic<uint64_t> pins{0};                     // live StackMapLookups on this snapshot
};

struct State {
    std::mutex writer;                                 // addSection, removeSection(s), parse*
    std::unique_ptr<Snapshot> live;                    // under writer
    std::atomic<Snapshot*> current{nullptr};           // live.get(), read by lookup()
    std::atomic<uint64_t> entering{0};                 // lookups between "load current" and "pin"
    std::vector<std::unique_ptr<Snapshot>> retired;    // under writer; freed when pins == 0
    // Live added sections by the pointer their caller passed: (id, size). Under writer.
    std::unordered_map<const uint8_t*, std::pair<StackMap::SectionId, size_t>> byCallerData;
    StackMap::SectionId nextId = 1;                    // under writer
};

constexpr size_t kRecentMax = 256;                     // Design, "Adding a section"

}  // namespace Elm::stackmap_detail
```

`StackMap` keeps one member, `std::unique_ptr<stackmap_detail::State> state_`. No `std::mutex` or
`std::atomic` appears in `StackMap.hpp`, so the header stays out of the TLA+ census.

`StackMapLookup` keeps the walk's data inline so that the one-section case touches no extra memory:

```cpp
class StackMapLookup {
public:
    // One indexed section with records, as `find` reads it.
    struct Entry {
        uint64_t lo = ~uint64_t(0), hi = 0;         // the section's span
        const StackMapIndex::Slot* slots = nullptr;
        size_t mask = 0;                            // slot count - 1
        const uint8_t* data = nullptr;              // the section's bytes
        uint64_t id = 0;                            // the section's id, for the duplicate message
    };
    // One level, as `find` reads it.
    struct LevelView {
        uint64_t lo = ~uint64_t(0), hi = 0;         // the level's union span
        uint32_t nClusters = 0;
        const uint64_t* starts = nullptr;
        const stackmap_detail::Cluster* clusters = nullptr;
        const Entry* entries = nullptr;
    };

    StackMapLookup() = default;
    StackMapLookup(StackMapLookup&& other) noexcept;     // takes other's pin
    StackMapLookup(const StackMapLookup&) = delete;
    StackMapLookup& operator=(const StackMapLookup&) = delete;
    StackMapLookup& operator=(StackMapLookup&&) = delete;
    ~StackMapLookup();                                   // unpins

    bool empty() const { return snap_ == nullptr; }
    StackMapRecordRef find(uint64_t returnAddress) const;

private:
    friend class StackMap;
    // The probe loop of `find` over one entry; used by `find`, `findInCluster` and
    // StackMap::checkDuplicates.
    static StackMapRecordRef probe(const Entry& e, uint64_t returnAddress);
    // Overlapping spans inside one level: every member whose span holds the address is probed.
    static StackMapRecordRef findInCluster(const LevelView& v, uint32_t cluster,
                                           uint64_t returnAddress, uint64_t* foundId);  // out of line
    // Both levels; out of line.
    StackMapRecordRef findInLevels(uint64_t returnAddress) const;

    uint64_t lo_ = ~uint64_t(0), hi_ = 0;   // union span: one compare rejects most frames
    bool levels_ = false;                   // false: exactly one section with records, in single_
    Entry single_;
    LevelView base_, recent_;
    stackmap_detail::Snapshot* snap_ = nullptr;   // the pinned snapshot; null when empty
};
```

### Building a level, and a snapshot

A level is built by the writer, under `writer`, before it is published; a walk never builds one.

- `sweep(Level&)` (private static): given `entries` sorted by `(lo, id)`, start a cluster at entry
  `i` with `hi = entries[i].hi`; while the next entry's `lo < hi`, add it and set
  `hi = max(hi, its hi)`; push `starts.push_back(cluster lo)` and
  `clusters.push_back({hi, first, count})`. Then `lo = starts.front()`, `hi = max cluster hi`
  (`lo = ~0, hi = 0` when there is no entry). Linear. No check here can fail: overlapping spans are
  legal (M3).
- `Level::records` and `functions` are the sums over the members' indexes.

The two snapshot forms:

- **Parse form** (`parse`, `parseInPlace`): `single` is the section; `base` and `recent` are
  null. Its index is built at the first `lookup()` under the section's own `call_once` (HEAP_098: today's
  behaviour and cost, unchanged for native executables and embedded programs).
- **Add form** (`addSection`, `removeSection(s)`): `single` is null; `base` and `recent` are levels
  whose every section is indexed.

### Lookup: what a walk pays

`lookup()` (once per walk):

```cpp
StackMapLookup StackMap::lookup() const {
    stackmap_detail::Snapshot* s = pinCurrent(*state_);      // noexcept: atomics only
    if (!s)
        return {};
    PinGuard guard(s);                                       // unpins on every exit but success
    StackMapLookup l;
    if (s->single) {
        ensureIndexed(*s->single);                           // parse form; may throw std::bad_alloc
        const StackMapIndex& ix = s->single->index;
        if (ix.records == 0)
            return {};                                       // guard unpins
        l.single_ = entryOf(*s->single);
        l.lo_ = ix.lo;
        l.hi_ = ix.hi;
    } else {
        const auto& b = *s->base;
        const auto& r = *s->recent;
        if (b.entries.size() + r.entries.size() == 0)
            return {};
        if (b.entries.size() + r.entries.size() == 1) {      // one section with records
            l.single_ = b.entries.empty() ? r.entries[0] : b.entries[0];
            l.lo_ = l.single_.lo;
            l.hi_ = l.single_.hi;
        } else {
            l.levels_ = true;
            l.base_ = viewOf(b);
            l.recent_ = viewOf(r);
            l.lo_ = std::min(b.lo, r.lo);
            l.hi_ = std::max(b.hi, r.hi);
        }
    }
    l.snap_ = guard.release();
    ++t_lookupsHeld;                                         // thread_local, see "Removing"
    return l;
}
```

- `entryOf(const Section&)` and `viewOf(const Level&)` (private static) fill an `Entry` /
  `LevelView` from the section's index or the level's vectors.
- `pinCurrent(State& st)` (private static, `noexcept`):

  ```cpp
  st.entering.fetch_add(1, std::memory_order_seq_cst);
  Snapshot* s = st.current.load(std::memory_order_seq_cst);
  if (s)
      s->pins.fetch_add(1, std::memory_order_relaxed);   // ordered by the release below
  st.entering.fetch_sub(1, std::memory_order_release);
  return s;
  ```

  `entering` is held for three instructions, not for the walk.
- `PinGuard` (in the `.cpp`): holds a `Snapshot*`; its destructor does
  `s->pins.fetch_sub(1, std::memory_order_release)` unless `release()` was called. A throw from the
  parse form's index build (`std::bad_alloc` from a slot table; `call_once` rethrows it and leaves
  its flag unset, so the next `lookup()` retries) therefore leaves no pin behind.
- `~StackMapLookup()`: if `snap_`, `snap_->pins.fetch_sub(1, release)` and `--t_lookupsHeld`. The
  move constructor moves `snap_` and copies the rest; the moved-from lookup has `snap_ == nullptr`.
  `empty()` is `snap_ == nullptr`: an empty lookup holds no pin.
- `ensureIndexed(Section&)` (private static): `if (!s.ready.load(acquire)) call_once(s.once, ...)`
  around `buildIndex`, then `ready.store(true, release)` (HEAP_098's pattern).
- `numRecords`, `numFunctions` and `verifySections` read a pinned snapshot with this pattern:

  ```cpp
  size_t StackMap::numRecords() const {
      stackmap_detail::Snapshot* s = pinCurrent(*state_);
      if (!s)
          return 0;
      PinGuard guard(s);                  // unpins on return or throw
      if (s->single) {
          ensureIndexed(*s->single);
          return s->single->index.records;            // numFunctions: index.functions
      }
      return s->base->records + s->recent->records;   // numFunctions: ...functions
  }                                       // verifySections: checkDuplicates(*s, error)
  ```

Cost per walk against today's one acquire load: three atomic read-modify-writes (`entering` twice,
`pins` once) and one at the end (`pins`), a seq_cst load and, in the parse form, an acquire load. It
does not depend on the number of sections: the spike measured 17-20 ns at 1 to 65,646 sections
(Runs). The compiler's self-compile runs about 1,800 collections (`plans/lazy-stackmap-index.md`,
M3), so well under 0.1 ms in a minute-long run.

`StackMapLookup::find(ra)` (once per frame):

```cpp
StackMapRecordRef StackMapLookup::find(uint64_t ra) const {
    if (ra < lo_ || ra >= hi_)                     // also rejects everything when empty
        return {};
    if (!levels_)
        return probe(single_, ra);                 // one section: today's work
    return findInLevels(ra);                       // out of line
}
```

`findInLevels(ra)` (`StackMap.cpp`):

```cpp
StackMapRecordRef found;
uint64_t foundId = 0;
for (const LevelView* v : {&base_, &recent_}) {
    if (ra < v->lo || ra >= v->hi)
        continue;                                  // the usual case for one of the two levels
    // The last cluster whose lo <= ra; branch-light, log2(n) steps.
    const uint64_t* base = v->starts;
    uint32_t len = v->nClusters;
    while (len > 1) {
        const uint32_t half = len / 2;
        base = base[half] <= ra ? base + half : base;
        len -= half;
    }
    const uint32_t ci = static_cast<uint32_t>(base - v->starts);
    const stackmap_detail::Cluster& c = v->clusters[ci];
    if (ra >= c.hi)                                // in a gap between two clusters
        continue;
    uint64_t id = 0;
    StackMapRecordRef r;
    if (c.count == 1) {
        r = probe(v->entries[c.first], ra);
        id = v->entries[c.first].id;
    } else {
        r = findInCluster(*v, ci, ra, &id);        // overlapping spans inside the level
    }
    if (!r)
        continue;
    if (found)
        fatalDuplicate(ra, foundId, id);           // the address is in both levels
    found = r;
    foundId = id;
}
return found;
```

`findInCluster(v, ci, ra, foundId)` (`__attribute__((noinline))` on GCC/Clang) probes every member
of cluster `ci` whose span holds `ra` (members are sorted by `lo`, so it stops at the first member
with `lo > ra`); a second hit calls `fatalDuplicate`. `fatalDuplicate` prints
`[gc] FATAL: return address 0x<ra> has stack map records in sections <a> and <b> (HEAP_100)`
to stderr with `std::fprintf` and calls `std::abort()`.

**Where duplicates are detected, and the cost.** At walk time, for the frames a walk actually meets
(inside a multi-member cluster, or an address inside both levels' spans). A duplicate no frame ever
reaches cannot give a wrong root, so it does not need to be fatal. With disjoint spans there is no
extra work. `verifySections` runs the full check on demand (tests, and a host that wants to fail
before the guest runs).

With one section, `find` does today's work: the range compare (on fields of the lookup, which the
walk keeps on its own stack), one predictable branch (`levels_`), the probe. Frames of C++ code
outside every span are rejected by the first compare, as today. In the lazy engine every unit lies in
the code slab (M19), and host code (runtime, kernels, libc, the resolver) lies outside it, so every
host frame is rejected by that compare.

### Adding a section

```text
addSection(data, size, ownership, loadBase, error):
  1. data non-null, size >= 16, data[0] == 3   else error "not an LLVM stack map v3 section ..."
  2. nf = first blob's numFunctions; 16 + 24*nf <= size
                                               else error "the first blob's function table runs
                                                          past the end of the section"
  3. copy the bytes (Copy) or keep the pointer (Borrow)
  4. index the section (buildIndex), on the calling thread, outside the lock
                                               std::bad_alloc: error "out of memory indexing the
                                                               section"
  5. under writer:
       if byCallerData holds data with the same size:
                                               error "these bytes are already section <id>"
       if the live snapshot is in parse form: index its section (ensureIndexed) and make it the
                                               only member of a new base level
       id = nextId++
       recent' = recent + the section          (its entry inserted at its sorted place; sweep)
       if recent' has more than kRecentMax sections:
           base' = merge(base, recent')        (std::merge of the two sorted entry vectors,
                                                sections concatenated, sweep)
           recent' = empty
       publish {base', recent'}
  6. return id
```

- **What is read before the lock:** the first header and the first blob's `numFunctions` field, then
  the whole section by `buildIndex` (today's body, unchanged except for the parameters and the table
  floor below). Indexing at add, not at the first walk, is the change against HEAP_098 for added
  sections only: it puts the work on the adding thread (a compile thread of 05, before the unit's
  code can be reached, M33f), never in a collection pause, and it gives the writer the span it needs
  to place the section. HEAP_098's laziness exists for a native executable's one large section
  (`eco --version` must not read it); `parse` and `parseInPlace` keep it.
- **The table floor.** `reserveFor` starts at 8 slots instead of 1024 (`StackMap.cpp:152`). A
  table is still at most half full and grows by doubling, so a section with r records takes
  `16 x 2^ceil(log2(2r))` bytes, at least 128. For the parse path this changes nothing measurable
  (a section with more than 512 records has the same table as today).
- **Why two levels.** Rebuilding one sorted level per add costs O(n) per add and O(n^2) for a run;
  the first draft's rebuild at the first walk after each change cost 2.4 ms at 20,000 sections and
  12 ms at 65,646 (Runs). With `recent` capped at `kRecentMax = 256`, an add copies at most 256
  entries, and every 256 adds one linear merge copies the `n` entries of `base`: amortized
  O(n / 256 + 256) per add, measured 3.7 µs mean at 20,000 and 5.9 µs at 65,646, the merge 0.64 ms
  and 2.1 ms at worst. 256 was chosen from the spike: 64 gave four times the merges for a smaller
  worst case (0.51 ms at 20,000); the merge is linear, so a host that needs a smaller worst case can
  lower the constant without any other change.
- **Duplicate-bytes check.** `byCallerData` maps the caller's pointer to the id (O(1), under
  `writer`; erased on removal). The first draft scanned every live section (O(n) per add, O(n^2)
  per run).
- **No address check at add time.** Overlap is legal (M3). The duplicate-bytes check catches the one
  likely caller mistake that is cheap to see (the same object added twice). Other duplicates (two
  objects at one address, e.g. a stale section never removed) are found at walk time or by
  `verifySections`.
- **A section with no function or no record** (a unit whose code has no statepoint) is accepted,
  takes part in no lookup, and can be removed like any other.
- **Several blobs in one section** are allowed, as today. An LLVM object has one blob per module.
- **`loadBase`** keeps its meaning per section: added to every function address. JIT callers pass 0,
  because they pass relocated bytes. Unrelocated bytes (an ELF file holds 0 in the function address
  fields) are a caller error the map cannot see; two such sections give duplicates at the first walk
  that meets one. Today's fallback to file bytes (`EcoJIT.cpp:229-236`) goes away with 05's IR
  path: the revised 05 reads the section from its slab memory through the memory manager's record
  (05 Design 9).
- **Several adders at once.** Indexing (step 4) runs in parallel on the adders' threads; the
  publication (step 5) is serialised by `writer`. With 8 threads adding 20,000 sections in random
  address order, all adds took 138 ms; the longest single add, queueing behind other adders' merges
  included, took 8.1 ms (Runs).

**Ownership.** `Copy` keeps a private copy, freed with the section. `Borrow` keeps the pointer: the
bytes must stay valid and unchanged until the section is removed and `removeSection(s)` returns, or
until the next `parse`/`parseInPlace`, or the map's destruction. For the JIT, `Borrow` avoids a
second copy of each unit's section (35 MB in all for a compiler-sized program); 05 passes `Borrow`
for the section memory in its code slab (`EcoJIT::linkObject` step 3), and 11's JITLink branch
calls the same `linkObject` step.

### Publishing, grace period, reclaiming

All under `writer`. `publishLocked(State&, std::unique_ptr<Snapshot> next)` (private static):

1. `retired.push_back(std::move(live))` (if not null); `live = std::move(next)` (may be null: the
   empty map).
2. `current.store(live.get(), seq_cst)`.
3. **Grace:** `while (entering.load(seq_cst) != 0) std::this_thread::yield();`
4. `reclaimLocked()`: erase every retired snapshot whose `pins.load(acquire) == 0`.

**Why it is safe.** A reader increments `entering` before it loads `current`; the writer stores
`current` before it loads `entering`; all are seq_cst, so they lie in one total order. A reader that
loaded the old pointer did so before the writer's store, so its increment is before the writer's
store too, and the writer reads a non-zero `entering` until that reader's `fetch_sub`. The reader
increments the snapshot's `pins` before that `fetch_sub(release)`; the writer's seq_cst load that
reads 0 synchronises with it, so the writer then sees the pin. A reader that loads `current` after
the store gets the new snapshot. Once the grace step has passed, no reader can newly pin a retired
snapshot, and `pins` of a retired snapshot only falls; `pins == 0` read with acquire after the
reader's release decrement means every use of it is over. Levels and sections are reference-counted
(`shared_ptr`), so a level or a removed section is freed with the last snapshot that names it.

**The grace wait cannot starve and never waits for a parked mutator.** `entering` covers three
instructions per `lookup()`, not a walk. A mutator parked in the resolver (M33e) is not inside
`lookup()` (a walk runs only inside a collection pause, which never happens in the resolver), so a
compile thread's publish never waits for it.

**Memory of retired snapshots.** In the lazy engine every add happens while no lookup is pinned
(the one mutator is parked or has not started), so step 4 frees the previous snapshot at once: its
`recent` level (at most 256 entries) and, after a merge, the old `base`.

### Removing

```text
removeSections(ids, count):
  if t_lookupsHeld != 0: fatal "[gc] FATAL: removeSection called by a thread that holds a
                         StackMapLookup (HEAP_100)", abort        (all builds)
  under writer:
    the live ids among `ids` (each found by binary search on the levels' ascending-id
    section vectors, or as the parse-form section); none: return 0
    base'   = base without them   (filter entries and sections in order, sweep), if any was there
    recent' = recent without them (the same), if any was there
    erase them from byCallerData
    publish {base', recent'}, or the empty map if both are empty      (includes the grace step)
    while some retired snapshot that names one of them has pins != 0: std::this_thread::yield()
    reclaimLocked()
  return the number removed
removeSection(id) = removeSections(&id, 1) == 1
```

- It waits **only** for lookups pinned on snapshots that contain a removed section. Lookups taken
  after the publish pin the new snapshot and never delay it. The wait is bounded by the longest walk
  still running on an old snapshot.
- **Cost.** One call removes any number of sections with one linear filter of the affected levels,
  one publish and one wait. Removing n sections one call each costs O(n^2): avoid it for more than a
  few hundred.
- **The self-deadlock is a mandatory check.** `thread_local uint32_t t_lookupsHeld` (in
  `StackMap.cpp`) counts the pinning lookups the calling thread holds, across every map.
  `removeSections` aborts with the message above when it is non-zero. The rule is therefore "no
  thread removes a section while it holds any `StackMapLookup`", slightly stricter than necessary (a
  lookup of another map would not block) and cheap to check. The counter is per-thread bookkeeping of
  the stack map, not heap state, so HEAP_053's limits on thread-local collection state do not apply;
  HEAP_100 says so.
- Holding `writer` while waiting blocks concurrent adds for at most one walk. A walk never takes
  `writer`, so it cannot deadlock with a remover.

**Who removes.** In `eco-run` nobody, while the program runs: units are never freed (M33f) and the
engine is never destroyed (M4). Removal is for hosts that free code:

- An engine that is destroyed frees its code: `EcoRunner` and `ecoc -emit=jit` after their
  program ran, and 05's unit tests (`JitObjects`, `JitStub`, `JitLazy`), which create several
  engines in one process. (The JIT E2E suite runs each program in its own child process, 05
  Current state 1, so one process rarely holds more than one engine; the map does not rely on it.)
  Every engine's sections must leave the map before its memory is freed (with `Borrow` this is a
  use-after-free otherwise; with `Copy` the map would grow without end, and later code at the
  same addresses would be duplicates). One `removeSections` per engine, in `~EcoJIT`.
- A link that fails gives its memory back without a section (05 adds the section only after a
  successful link, contract item 3). A unit that fails after the add keeps both until teardown.

### Replacing everything

`parse` and `parseInPlace` keep their contract: no other use of the map may run concurrently,
neither `lookup()` nor `addSection`/`removeSection(s)`. `replaceAll(data, size, loadBase, ownership)`
(private): under `writer`, `current.store(nullptr, seq_cst)`, move `live` (if any) to `retired`,
clear `byCallerData`, then `reclaimLocked()`, which frees every retired snapshot whose pins are 0
(no wait: the contract says no lookup is in use). A snapshot still pinned is kept in `retired` and
freed by a later `reclaimLocked`: today a `StackMapLookup` kept, unused, across a parse is harmless
(its destructor is trivial), and its new destructor decrements its snapshot's pin count, so freeing
that snapshot here would make the destructor write freed memory. Then, if the header is valid
(`data`, `size >= 16`, `data[0] == 3`), publish a parse-form snapshot of one section and return
true; else return false (the map is empty, as today). It reads nothing but the first header
(HEAP_098). A later `removeSection` of an id from before returns false.

```cpp
bool StackMap::parse(const uint8_t* d, size_t n, uint64_t b) { return replaceAll(d, n, b, Ownership::Copy); }
bool StackMap::parseInPlace(const uint8_t* d, size_t n, uint64_t b) { return replaceAll(d, n, b, Ownership::Borrow); }
```

### The global instance

`globalStackMap()` becomes a deliberately leaked instance, so a mutator still collecting while the
process exits (an embedding host's `exit` with the eco thread alive) never touches a destroyed
`State`:

```cpp
StackMap& globalStackMap() {
    static StackMap* const m = new StackMap;   // never destroyed
    return *m;
}
```

`g_stackMap` is deleted. The function-local static is initialised on first use, thread-safely; no
static initialiser calls `globalStackMap()` today (grep, 2026-12-14).

### Cost as a function of the section count

From the scale spike of this round (Runs, "Scale spike"): the 231,702 records of the compiler
binary, with dense synthetic function addresses, cut into n sections of consecutive functions (one
"unit" each), random record addresses probed (a cold-cache upper bound: real walks revisit the same
return addresses). The amended design is "B" there; "A" is the first draft.

| n sections | records per section | add, mean / worst (µs) | first walk after a change | `lookup()` (ns) | hit (ns) | miss inside the span (ns) | heap per section (bytes) |
|---|---|---|---|---|---|---|---|
| 1 | 231,702 | (parse path) | index build once, 4.3-5.6 ms | 17-20 | 83-90 | 24-28 | 8.4 MB (the table) |
| 100 | 2,317 | 23 / 65 | nothing | 17 | 120 | 55 | 109,808 |
| 1,000 | 231.7 | 4.8 / 32 | nothing | 17 | 134 | 70 | 11,252 |
| 5,000 | 46.3 | 3.0 / 222 | nothing | 17 | 159 | 88 | 2,363 |
| 20,000 | 11.6 | 3.7 / 788 | nothing | 17 | 187 | 103 | 803 |
| 20,000, 8 threads, random order | 11.6 | 6.9 / 8,107 (queueing) | nothing | 17 | 225 | 148 | 803 |
| 65,646 | 3.5 | 5.9 / 2,358 | nothing | 17 | 222 | 125 | 484 |
| first draft (A), 20,000 | 11.6 | 72 / 300 | 2.4 ms rebuild | 22 | 195 | 105 | 809 |
| first draft (A), 65,646 | 3.5 | 378 / 1,582 | 11.9 ms rebuild | 20 | 221 | 120 | 528 |
| floor of 1024 slots, 20,000 | 11.6 | 10.5 / 1,382 | nothing | 17 | 222 | 89 | 16,685 |

As functions of n (sections) and r (records in a section):

- **Per frame with a record:** about `85 + 8.5 x log2(n)` ns cold (one binary search over the
  clusters' starts, then one probe); about 190 ns at 20,000 sections against 85 ns for one.
- **Per frame outside every span** (every host frame): one or two compares, 2-3 ns, any n.
- **Per walk:** `lookup()`, 17-20 ns, any n; no index or snapshot is ever built in a pause in the
  add form.
- **Per add:** amortized O(log n + n / 256 + 256) work, plus indexing the section's r records;
  worst case one linear merge, about 30 ns per section of `base` (0.64 ms at 20,000).
- **Memory per section:** about 350 bytes (the `Section`, its `shared_ptr` control block, its entry
  in a level, its cluster, its `byCallerData` node) plus the table, `16 x 2^ceil(log2(2r))` bytes
  (at least 128). 20,000 sections of 11.6 records: 16 MB; with today's 1024-slot floor it would be
  334 MB.

**What the GC's root scan costs with many sections.** A walk over F frames, of which R have a
record, costs `lookup()` + F x (2-3 ns) + R x (85 + 8.5 log2 n) ns in the map, against today's
R x 85 ns. A compiler-sized lazy run at 20,000 sections and 1,000 record frames per walk spends about
0.19 ms per walk in the map instead of 0.085 ms; the unwinder's own per-frame cost (08) is larger
than either. Nothing else in a pause depends on n. The first draft added a full snapshot rebuild
(2.4-12 ms) to the first walk after every change, which in a lazy run is nearly every walk early in
the run; that is gone.

**Overlapping spans** were not measured in the scale spike (all units are disjoint, as 05's
one-block-per-unit placement makes them). The overlap path is the first
draft's, unchanged, and is covered by the tests and by the benchmark's `--interleave` (step 3).

**Alternatives considered:**

| design | per frame | per change | lost because |
|---|---|---|---|
| probe each section in turn | O(n) probes | none | 20,000 probes per frame |
| one merged hash table per snapshot | today's, for any n | rebuild of every record per change (16 ms for the compiler) | a lazy run changes the set thousands of times |
| one sorted level per snapshot, built at the first walk after a change (first draft) | + log2(n) compares | O(n) copy per add, O(n log n) sort in the next pause | measured O(n^2) per run: 1.3 s of adds and 2.4 ms per rebuild at 20,000; 25 s and 12 ms at 65,646 |
| one sorted level, kept sorted at add (insert in place) | + log2(n) compares | O(n) copy per add, on the adder | still O(n^2) per run (about 1 s of copying at 20,000) |
| many geometric levels (Bentley-Saxe) | + log2(n) compares per level, log2(n) levels | O(log n) amortized | two levels already make adds a few µs; every extra level costs every frame |
| a page table keyed by `ra >> 16` over the slab | one load, then one probe | rebuild of the touched pages | needs the slab's range in the stack map; kept as the fallback if a measurement shows the binary search matters (Risks) |
| two levels, index at add (chosen) | + log2(n) compares, + one compare for the second level | O(256) copy, one O(n) merge per 256 adds | none |

### Threading and GC timing

| who | calls | when |
|---|---|---|
| the mutator (one per process, HEAP_007) | `lookup()`, then `find` per frame | inside its own pause, at every minor, major and cycle start |
| test harnesses with several mutators (CR-012, test-only) | the same, each on its own stack | their own pauses, possibly at once |
| GC helpers, mark and background gangs | nothing | (M1 AUDIT 2026-12-11) |
| the lazy engine (05), up front | `addSection` per linked unit (the units of `__eco_init_globals` and `eco_main`, the pinned units, and under `--eager` every unit; the data unit has no section) | before `loadProgram` returns, from the compile threads, one link at a time (05's `linkMutex_`) |
| the lazy engine (05), during the run | `addSection` per unit | from a compile thread, while the mutator is parked in the resolver (M33e), in M33f's order |
| speculative lowering (06) | nothing | it lowers ahead but links (and so adds) only on demand, while the mutator is parked (06 Design 2) |
| JIT teardown (`EcoRunner`, `ecoc` after the program ran; 05) | `removeSections` once per engine, in `~EcoJIT` | after the guest's heap is gone and the compile threads joined |
| `eco-run` (07 on 05) | never removes | units are never freed (M33f) |
| start-up of native and embedded programs | `parseInPlace` (from `installStackMap` after 02) | the eco thread, before any collection and any JIT |

**Why a walk may use a snapshot older than the newest one.** A frame on the walking thread's stack
belongs to code that thread entered before the walk began. In the lazy engine a compile thread
calls `addSection` before the slot stores and before it marks the unit `Published` under the
scheduler's mutex (05 Design 9 steps 3, 8, 10), and every unit is linked either before
`loadProgram` returns (the host waited in `UnitScheduler::runAll`, under the same mutex) or while
the mutator waits in `UnitScheduler::demand` for it (05 Design 8; 06 keeps this: it publishes only
on demand). The mutator's return from that wait, or from `loadProgram` and the thread start of
02's program thread, synchronises with the compile thread, so the snapshot publication
happens-before any code of the unit runs and before the walk's `lookup()`, whose seq_cst load of
`current` sees it or a later one. A section added during the walk cannot describe a frame on that
stack.

**Why nothing waits for the parked mutator (M33e).** While the mutator is parked in the resolver it
holds no `StackMapLookup` (it is not in a pause) and is not inside `lookup()`. `addSection` takes
`writer` (never taken by a walk), waits in the grace step only for a reader inside `lookup()`'s three
instructions, and never waits for pins. So a compile thread's `addSection` completes without the
mutator moving, as M33e requires of everything the resolver waits for.

**Why the walk never misses a removed section it needs.** Contract item 3.

**Fork.** The writer lock is **not** a `GCFork` layer. Only JIT hosts take it after start-up (a
native or embedded program takes it once, in `parseInPlace`, before anything could fork), and a JIT
host is not fork-safe anyway: ORC holds LLVM locks on its own threads, and 05's compile threads do
not exist in a child. HEAP_100 states the limit: a process must not fork while a thread is inside
`addSection`, `removeSection(s)`, `parse` or `parseInPlace`. A child forked while another thread was
between `entering.fetch_add` and `fetch_sub` inherits a count that never drops, so every later
publish in that child spins; a child forked while another thread held a lookup inherits that pin,
so retired snapshots stay and a removal of a section they name waits forever. HEAP_100 forbids
`addSection` and `removeSection(s)` in a forked child (HEAP_007: the walking mutator's heap is
dead in such a child anyway). No production path forks (SYS_007: children start with
`posix_spawn`), and in 05 and 06 every add runs while the mutator is parked or before `main`, so
the mutator, the one thread that could fork, is never forking while an add runs. Registering a
fork layer was considered: it would add a lock to M7's `LockOrder` model for a case no supported
process meets. **Ruled (M35):** the writer lock stays a plain leaf lock, not a `GCFork` layer.

**Memory orders, summarised.** Reader: `entering.fetch_add(seq_cst)`, `current.load(seq_cst)`,
`pins.fetch_add(relaxed)`, `entering.fetch_sub(release)`, in the parse form `section.ready` acquire;
at the end `pins.fetch_sub(release)`. Writer: `current.store(seq_cst)`, `entering.load(seq_cst)`,
`pins.load(acquire)`. Index builds: under `call_once`, then a release store of `ready` (HEAP_098's
pattern); a level is built by the writer before the seq_cst store that publishes it, so a reader
that loads the new `current` sees the complete level.

**Platforms.** Nothing here is platform-specific: `std::mutex`, `std::atomic`, `std::call_once`,
`thread_local`, `std::unordered_map` on Linux glibc, static musl (HEAP_098's `call_once` fork limit
applies per parse-form section), macOS arm64 (libc++) and Windows. The section format is the same on
ELF, Mach-O and COFF. The death tests are POSIX-only (fork), as `runDeathChild` is.

### The stack map format points that matter with several sections

- **Version.** Every blob starts with version byte 3; indexing stops at another byte, as today.
  `addSection` rejects a section whose first byte is not 3.
- **Function records** are the only source of a record's address (`function address + instruction
  offset`); the association is blob-local and positional. A section never needs another section to
  be read, which is what makes per-section indexes possible.
- **Constants table:** skipped, as today.
- **Relocated addresses.** The function address fields are 64-bit absolute relocations. The JIT must
  hand over bytes after relocation (loadBase 0); see "Adding a section".
- **Duplicate return addresses:** within a section, the later record wins, as today. Across
  sections, a duplicate met by a walk is fatal; `verifySections` finds all of them.

### Error reporting

| condition | where found | result |
|---|---|---|
| null, fewer than 16 bytes, version byte not 3 | `addSection` | returns 0, `*error` set, map unchanged |
| first blob's function table past the end | `addSection` | the same |
| out of memory while indexing | `addSection` | the same ("out of memory indexing the section") |
| the same `(data, size)` already a live section | `addSection` | the same, the message names the id |
| unknown id | `removeSection` / `removeSections` | false / not counted |
| caller holds a `StackMapLookup` | `removeSection(s)` | `[gc] FATAL ... (HEAP_100)`, `abort()`, all builds |
| overlapping or interleaved spans | level build | nothing: legal (M3) |
| a return address with records in two sections, met by a walk | `find` | `[gc] FATAL: return address ... (HEAP_100)`, `abort()` |
| the same, asked for | `verifySections(&error)` | returns false, `error` names the address and both ids; does not abort |
| malformed records (truncated) | indexing | as today: `assert` only (`StackMap.hpp:228-229`) |
| `parse`/`parseInPlace` of a bad header | as today | returns false, map empty |

`verifySections` (private helper `checkDuplicates(const Snapshot&, std::string*)`): within each
level, for every cluster with `count >= 2`, for every member, for every used slot of its index,
probe every other member whose span contains that return address; across levels, for every used slot
of every `recent` section, look the address up in `base` (the binary search and probe of `find`).
Report the first hit as `return address 0x<ra> has stack map records in sections <a> and <b>`.
Cost: O(records in multi-member clusters x cluster size + records in `recent` x log2 n); 0 for the
first term when no spans overlap.

## Implementation steps

Work in the `build` preset tree, from `/work` (every relative path below is relative to it).
Build only the targets named. Run each test command once, as `<command> 2>&1 | tee /tmp/<file>`,
and read the file; never run two test binaries of one tree at once. `$S` is a scratch folder,
`S=/tmp/stackmap-07; mkdir -p $S`. "V1" below is the `--version` start-up measurement (the lazy
plan called it M1; renamed here so it is not confused with TLA+ model M1).

### Step 0: record the baseline

1. **Synthetic addresses in the benchmark** (it does not depend on the StackMap API, so it is done
   before the baseline). In `benchmarks/stackmap-bench.cpp`, after `readStackMapSection`: if every
   function address in the section is 0 (a PIE: eco executables are, and the compiler binary of
   2026-12-12 was, its stack map relocated at load), rewrite the in-memory copy: walk the blobs as
   `referenceDecode` does, keep a running address starting at `0x7f0000000000`, give each function
   that address, and advance it past the function's largest record instruction offset plus 16,
   rounded up to 16 (`buf` at `stackmap-bench.cpp:262` becomes non-const for this). Print
   `synthetic addresses: yes` (else `synthetic addresses: no`). Then decode and measure as before.
   Without it every return address of a PIE is its instruction offset and most records collide.
   (The `decode` of `/tmp/claude-1000/s/431616078055/scratchpad/jit-series/lazy/07/scale.cpp` does
   the same, if that folder still exists.)
2. **The measurement binaries.** Verify first:

   ```bash
   ls -l build/compiler/build-kernel/bin/eco-compiler-boot.mlir
   free -g | awk '/Mem:/{print $7}'
   ```

   - **The MLIR exists and at least 6 GiB are available:** lower the compiler as
     `plans/lazy-stackmap-index.md` "Measurements" describes (about 34 s, 4.4 GiB):

     ```bash
     cp build/compiler/build-kernel/bin/eco-compiler-boot.mlir $S/compiler.mlir
     cmake --build build --target EcoRuntimeStatic EcoEntryStatic eco-boot-native 2>&1 | tee /tmp/smb-07-boot.txt
     build/runtime/src/codegen/eco-boot-native $S/compiler.mlir -o $S/eco-base 2>&1 | tee -a /tmp/smb-07-boot.txt
     ```

     `B=$S/eco-base`; keep it and `$S/compiler.mlir`: step 5 lowers the same MLIR again.
   - **The MLIR does not exist** (it does not on 2026-12-15; only `--target bootstrap` writes it,
     and that run is the user's, index open decision 9): the compiler rows and V1 are
     `not evaluated` in "Runs" with that reason, and `B` is the AOT E2E executable with the largest
     stack map section:

     ```bash
     for f in build/test/aot-e2e/*/aot-bin/*; do
       h=$(readelf -SW "$f" 2>/dev/null | awk '/llvm_stackmaps/{print $6}')
       [ -n "$h" ] && echo "$((16#$h)) $f"
     done | sort -n > $S/sections.txt
     tail -1 $S/sections.txt
     ```

     On 2026-12-15 this is about 2.4 MB (`WideClosureArity2047Test`). Copy it to `$S/aot-base` and
     set `B=$S/aot-base`, so a later E2E run cannot replace it. If `$S/sections.txt` is empty (no
     AOT E2E run in this tree), stop and ask the user for a run of `run-aot-e2e` (a gate).
   - **The MLIR exists but less than 6 GiB is free:** wait and check again; do not lower.

   Also pick the small binary for the concurrency runs (step 3.4): the first line of
   `$S/sections.txt` whose size is between 50,000 and 200,000 bytes; copy it to `$S/small` and set
   `BIN=$S/small`.
3. Benchmark arm 4 against the current tree, once, with load below 1.0 (`cat /proc/loadavg`):

   ```bash
   clang++ -std=c++20 -O2 -g -UNDEBUG -DBENCH_API=4 -Iruntime/src/allocator \
       benchmarks/stackmap-bench.cpp runtime/src/allocator/StackMap.cpp -pthread -o $S/smb-base
   $S/smb-base $B --verify 2>&1 | tee /tmp/smb-base.txt
   ```

4. V1 (compiler only): `for i in $(seq 20); do /usr/bin/time -f "%e %M" $S/eco-base --version
   >/dev/null 2>>$S/v1-base.txt; done`; record the median wall and the median max RSS.
5. Write the numbers into the "Runs" section at the end of this file, with the path and section
   size of `B`.

Check: `/tmp/smb-base.txt` contains `synthetic addresses:` and `verify OK`; `parse_us`,
`first_query_us`, `hit_ns`, `miss_ns`, and V1 or its `not evaluated` reason, are written in "Runs".

### Step 1: restructure the internals, same public API

Files: `runtime/src/allocator/StackMap.hpp`, `runtime/src/allocator/StackMap.cpp`.

1. Header: add the `stackmap_detail` declarations (with the complete `Cluster`); `#include
   <string>`; the new `StackMapLookup` (as in "Types"); in `StackMap`: `SectionId`, `Ownership`,
   the member `std::unique_ptr<stackmap_detail::State> state_`, and these private static members:

   ```cpp
   static void buildIndex(const uint8_t* data, size_t size, uint64_t loadBase, SectionId id,
                          StackMapIndex& out);          // today's body; debug dumps use the id
   static void ensureIndexed(stackmap_detail::Section& s);
   static StackMapLookup::Entry entryOf(const stackmap_detail::Section& s);
   static StackMapLookup::LevelView viewOf(const stackmap_detail::Level& l);
   static void sweep(stackmap_detail::Level& l);
   static stackmap_detail::Snapshot* pinCurrent(stackmap_detail::State& st) noexcept;
   static void publishLocked(stackmap_detail::State& st,
                             std::unique_ptr<stackmap_detail::Snapshot> next);
   static void reclaimLocked(stackmap_detail::State& st);
   bool replaceAll(const uint8_t* data, size_t size, uint64_t loadBase, Ownership ownership);
   ```

   and in `StackMapLookup` the private `probe`, `findInCluster` and `findInLevels` (see "Types").
   `checkDuplicates` and the level edits are added in step 2.

   Delete `Lazy`, `reset`, the old `buildIndex` member, and the members `owned_`, `data_`, `size_`,
   `load_base_`, `lazy_`. `StackMap()` creates `state_`; `~StackMap()` stays defaulted in the
   `.cpp` (it must be, since `State` is incomplete in the header). `<memory>` is already
   included (`StackMap.hpp:31`); add `<string>`.
2. `.cpp`: define `Section`, `Level`, `Snapshot`, `State`, `kRecentMax` (as in "Types"),
   `PinGuard`, the `thread_local uint32_t t_lookupsHeld` and `[[noreturn]] void
   fatalDuplicate(uint64_t ra, uint64_t a, uint64_t b)` (file scope, anonymous namespace), and the
   members of step 1.1. Add `#include <string>`, `#include <thread>` (for
   `std::this_thread::yield`), `#include <unordered_map>` and `#include <algorithm>` to the `.cpp`.
   `buildIndex`: today's body with `data_`, `size_`, `load_base_` replaced by the parameters.
   Replace the function-`static size_t debugCount` (`StackMap.cpp:312`) by a local
   `size_t debugCount = 0;` at the top of `buildIndex`, so each build prints its own first 20
   records and two concurrent builds share nothing; prefix the dump lines and the summary line with
   `section <id>`. In `reserveFor`, change `size_t cap = 1024;` (`StackMap.cpp:152`) to
   `size_t cap = 8;` and its comment to say the table is sized by the section's own records.
3. `parse`/`parseInPlace` on `replaceAll` (parse-form snapshots); `lookup()`, `find`,
   `findInLevels`, `findInCluster` (they can be reached only once levels exist, but compile them
   now), `~StackMapLookup`, the move constructor; `numRecords`/`numFunctions` with the pattern of
   "Lookup" (0 for an empty map).
4. `globalStackMap()` as in "The global instance"; delete `g_stackMap`.
5. Header comments: rewrite the file header's second paragraph (`StackMap.hpp:16-22`) and the class
   comments of `StackMapRecordRef` (`:67`), `StackMapLookup` (`:162-166`) and `StackMap`
   (`:182-190`): several sections; a parsed section indexed once, lazily, an added one at add; refs
   valid until their section is removed, the next parse, or the map's destruction; `find` writes
   nothing, `lookup()` and the lookup's destructor update the snapshot's pin count; a thread holding
   a lookup must not remove a section; the thread-safety table of "Threading". Write every new
   comment that would contain `mutex`, `atomic`, `memory_order`, `fetch_add` or `fetch_sub` with
   `//`, never inside `/** */`, so `StackMap.hpp` stays outside the census regex.

Check (expected: all pass, no new warnings):

```bash
cmake --build build --target test 2>&1 | tee /tmp/stackmap-step1-build.txt
build/test/test --filter StackMap 2>&1 | tee /tmp/stackmap-step1.txt
build/test/test --filter StackUnwind 2>&1 | tee /tmp/stackunwind-step1.txt
grep -nE 'std::atomic|atomic_ref|memory_order|compare_exchange|fetch_(add|sub|or|and)|[.]exchange[(]|atomic_thread_fence|mutex|lock_guard|unique_lock|condition_variable|SpinMutex|pthread_atfork|std::thread' \
    runtime/src/allocator/StackMap.hpp | grep -v '^[0-9]*: *//'          # prints nothing
clang++ -std=c++20 -DECO_GC_DEBUG=1 -Wall -c -Iruntime/src/allocator \
    runtime/src/allocator/StackMap.cpp -o $S/stackmap-gcdebug.o 2>&1 | tee /tmp/stackmap-gcdebug.txt
```

The two test runs run one after the other, never at once.
`grep -E 'error|warning' /tmp/stackmap-step1-build.txt`
shows nothing new; both test files end with their pass summary and no `FAIL`: all 15 existing
`StackMap` cases (14 unit, 1 property) and the `StackUnwind` suite. The grep pattern is the census
regex `CONC_RE` (`test/scripts/check-tla-manifest.sh:75`). The last command compiles the
`ECO_GC_DEBUG` dump code (the `dev` preset defines `ECO_GC_DEBUG=1`, `CMakeLists.txt:89-90`; its
tree is `debug/`, not configured here) and must print nothing. Arm 4 of the benchmark builds
against the new tree (`-DBENCH_API=4`, as in step 0): its `Query` move-constructs its
`StackMapLookup` from a prvalue (`stackmap-bench.cpp:79-80`).

### Step 2: `addSection`, `removeSection(s)`, `numSections`, `verifySections`

Files: `StackMap.hpp`, `StackMap.cpp`, `test/allocator/StackMapTest.cpp`.

1. Declarations with doc comments (the "Provides" block; the contract items as the comments).
2. Private static level edits (`StackMap.cpp`), each building a new `Level` and calling `sweep`:

   ```cpp
   // `l` plus `s` (indexed), its entry inserted at its sorted place.
   static std::shared_ptr<const Level> withSection(const Level& l, std::shared_ptr<Section> s);
   // The two levels as one: sections concatenated (base's ids are all below recent's),
   // entries by std::merge with the (lo, id) order.
   static std::shared_ptr<const Level> merged(const Level& base, const Level& recent);
   // `l` without the sections whose ids are in the sorted vector `ids`; order kept.
   static std::shared_ptr<const Level> without(const Level& l, const std::vector<SectionId>& ids);
   ```

3. `addSection`:

   ```cpp
   StackMap::SectionId StackMap::addSection(const uint8_t* data, size_t size, Ownership ownership,
                                            uint64_t loadBase, std::string* error) {
       using namespace stackmap_detail;
       auto fail = [error](std::string why) -> SectionId {
           if (error) *error = std::move(why);
           return 0;
       };
       if (!data || size < 16 || data[0] != 3)
           return fail("not an LLVM stack map v3 section (fewer than 16 bytes, or version byte not 3)");
       uint32_t nf;
       std::memcpy(&nf, data + 4, 4);
       if (16 + static_cast<uint64_t>(nf) * 24 > size)
           return fail("the first blob's function table runs past the end of the section");
       auto sec = std::make_shared<Section>();
       try {
           sec->callerData = data;
           if (ownership == Ownership::Copy) {
               sec->owned.assign(data, data + size);
               sec->data = sec->owned.data();
           } else {
               sec->data = data;
           }
           sec->size = size;
           sec->loadBase = loadBase;
           ensureIndexed(*sec);                      // on this thread, outside the lock
       } catch (const std::bad_alloc&) {
           return fail("out of memory indexing the section");
       }

       State& st = *state_;
       std::lock_guard<std::mutex> g(st.writer);
       if (auto it = st.byCallerData.find(data);
           it != st.byCallerData.end() && it->second.second == size)
           return fail("these bytes are already stack map section " +
                       std::to_string(it->second.first));
       static const auto kEmptyLevel = std::make_shared<const Level>();
       std::shared_ptr<const Level> base = kEmptyLevel, recent = kEmptyLevel;
       if (st.live && st.live->single) {             // parse form: its section becomes base
           ensureIndexed(*st.live->single);
           base = withSection(*kEmptyLevel, st.live->single);
       } else if (st.live) {
           base = st.live->base;
           recent = st.live->recent;
       }
       sec->id = st.nextId++;
       const SectionId id = sec->id;
       st.byCallerData[data] = {id, size};
       recent = withSection(*recent, std::move(sec));
       if (recent->sections.size() > kRecentMax) {
           base = merged(*base, *recent);
           recent = kEmptyLevel;
       }
       auto next = std::make_unique<Snapshot>();
       next->base = std::move(base);
       next->recent = std::move(recent);
       publishLocked(st, std::move(next));
       return id;
   }
   ```

   A `std::bad_alloc` under the lock (a level's vectors) propagates to the caller with the map
   unchanged (nothing is published before the last line); 05 reports it as a lowering failure
   (M33g).
4. `removeSections` and `removeSection` as in "Removing". The wait loop:

   ```cpp
   auto names = [&removed](const stackmap_detail::Snapshot& s) {
       for (const stackmap_detail::Level* l : {s.base.get(), s.recent.get()})
           if (l)
               for (const auto& sec : l->sections)
                   if (std::binary_search(removed.begin(), removed.end(), sec->id)) return true;
       return s.single && std::binary_search(removed.begin(), removed.end(), s.single->id);
   };
   for (;;) {
       bool busy = false;
       for (const auto& r : st.retired)
           if (names(*r) && r->pins.load(std::memory_order_acquire) != 0) { busy = true; break; }
       if (!busy) break;
       std::this_thread::yield();
   }
   reclaimLocked(st);
   ```

   (`names` is linear in a retired snapshot's size; it runs only while a walk is pinned on an old
   snapshot, which in practice is never at teardown.)
5. `numSections()`: `pinCurrent`, then 1 for the parse form, else
   `base->sections.size() + recent->sections.size()` (0 if null), unpin through `PinGuard`.
6. `verifySections(std::string* error)`: the pattern of "Lookup", then `checkDuplicates` (a new
   private static member of `StackMap`,
   `static bool checkDuplicates(const stackmap_detail::Snapshot& s, std::string* error);`, see
   "Error reporting"; it probes through `StackMapLookup::probe`); true for an empty map.
7. `hasRecords()` stays `!lookup().empty()`.
8. Test-only fault hook for case 17: a private `static bool s_failNextIndexBuild` and a public
   `static void failNextIndexBuildForTesting()` that sets it. `buildIndex` begins with
   `if (s_failNextIndexBuild) { s_failNextIndexBuild = false; throw std::bad_alloc(); }`. Its doc
   comment says it is for single-threaded tests only. (A plain `bool`, so the census is unchanged
   by it.)
9. The new tests of "Tests" (cases 1-26 and P2).

Check: `cmake --build build --target test 2>&1 | tee /tmp/stackmap-step2-build.txt`, then
`build/test/test --filter StackMap 2>&1 | tee /tmp/stackmap-step2.txt`; the summary line shows
all 42 `StackMap` cases passing (15 old, 27 new; on a non-POSIX host the 2 death cases are not
registered), `grep FAIL /tmp/stackmap-step2.txt` prints nothing, and no case takes more than
10 s except cases 21 and 23-24 (at most 60 s each).

### Step 3: benchmark arm 5 and the concurrency checks

File: `benchmarks/stackmap-bench.cpp`.

1. (Synthetic addresses: done in step 0.1.)
2. **`BENCH_API == 5`** (the `#error` at `stackmap-bench.cpp:44-46` accepts 5): everything arm 4
   does, plus:
   - `--sections N`: re-serialize the decoded records into N sections of contiguous functions (in
     address order, cut so that each section holds about the same number of functions and at least
     one record; N is lowered to the number of functions with records if it is larger, and the value
     used is printed as `sections=`), each one v3 blob (functions; no constants; records with their
     locations; live-out count 0), written by a copy of the test's `SectionBuilder`; add each with
     `addSection(..., Ownership::Borrow)`. `--sections 0` adds one section per original blob (byte
     slices of the read section after step 0.1's rewrite, which are 8-byte aligned). Without
     `--sections`, `parseInPlace` as arm 4.
   - `--synthetic N,R` (instead of an ELF path): N sections of R records each, every record with 4
     `Indirect` locations, function addresses dense from `0x7f0000000000`, built with the same
     `SectionBuilder`; so the scale rows do not need a compiler-sized binary. `--synthetic 1,R`
     gives the single-section comparison on the same data shape.
   - `--add-threads T`: the adds are spread over T threads (section k on thread k mod T), started
     together; `--shuffle`: the add order is a fixed pseudo-random permutation (seed 42) instead of
     address order.
   - `--interleave`: with `--sections N` (N >= 2), deal the functions to the N sections round-robin
     instead of in contiguous runs, so every section's span overlaps every other's (one cluster).
     This measures the overlap path (it is the worst case).
   - prints `add_us` (all adds together, wall), `add_mean_us`, `add_max_us` (the longest single
     `addSection` call), `first_query_us`, `hit_ns`, `miss_ns`, `outside_ns` (an address below every
     span), `lookup_ns` (average of 1,000,000 `lookup()` plus destruction), `heap_per_section`
     (bytes: `mallinfo2().uordblks + hblkhd` before the first add and after the first query,
     divided by the section count; glibc only, else `n/a`; this is the check that each table is
     sized by its own records), `sections=`, and `interleaved=1` when
     `--interleave` is set.
   - `--verify` checks every record through the multi-section map, and that `verifySections`
     returns true.
   - `--churn` with `--threads N` (N >= 2): thread 0 removes and re-adds the last section in a
     loop of 1,000 rounds; after each add it waits (yield loop, 5 s deadline per round) until a
     reader has found a record of that section under the current generation (an
     `std::atomic<uint64_t>` the readers write), then removes it. The other threads loop until
     thread 0 is done: each pass takes a fresh `lookup()`, looks up every address of the other
     sections (all must be found with their locations) and of the churned section (found or not;
     when found, its locations must match). It prints `churn OK rounds=<r> overlapped=<k>`, where
     `overlapped` counts rounds in which a reader found the churned section; it fails if any
     mismatch occurred, a round hit its deadline, or `overlapped < rounds`.
3. Add the `BENCH_API 5` line and the new flags to the comment block at `stackmap-bench.cpp:10-20`.
4. ThreadSanitizer, with g++ (the clang here has no TSan runtime):

   ```bash
   SRC=benchmarks/stackmap-bench.cpp
   g++ -std=c++20 -O1 -g -fsanitize=thread -DBENCH_API=5 -Iruntime/src/allocator $SRC \
       runtime/src/allocator/StackMap.cpp -pthread -o $S/smb-tsan
   $S/smb-tsan $BIN --sections 16 --threads 8 --churn 2>&1 | tee /tmp/smb-tsan.txt
   $S/smb-tsan $BIN --sections 16 --interleave --threads 8 --churn 2>&1 | tee /tmp/smb-tsan-il.txt
   $S/smb-tsan --synthetic 2000,4 --add-threads 8 --shuffle --threads 4 --churn 2>&1 | tee /tmp/smb-tsan-scale.txt
   grep -c "WARNING: ThreadSanitizer" /tmp/smb-tsan.txt /tmp/smb-tsan-il.txt /tmp/smb-tsan-scale.txt   # 0, 0, 0
   grep "churn OK" /tmp/smb-tsan.txt /tmp/smb-tsan-il.txt /tmp/smb-tsan-scale.txt                       # three lines
   ```

   `$BIN` is the small binary of step 0.2 (50-200 KB of stack map), which keeps TSan fast. The
   third run crosses several merges (2,000 sections, `kRecentMax` 256) while readers walk. No run
   here makes an index build fail: under g++ TSan a `call_once` retry after an exception hangs
   (Risks).
5. The optimised arms, used by the check below and by step 5:

   ```bash
   clang++ -std=c++20 -O2 -g -UNDEBUG -DBENCH_API=4 -Iruntime/src/allocator $SRC \
       runtime/src/allocator/StackMap.cpp -pthread -o $S/smb-4
   clang++ -std=c++20 -O2 -g -UNDEBUG -DBENCH_API=5 -Iruntime/src/allocator $SRC \
       runtime/src/allocator/StackMap.cpp -pthread -o $S/smb-5
   $S/smb-5 $B --sections 0 --verify 2>&1 | tee /tmp/smb-5-verify-s0.txt
   $S/smb-5 $B --sections 16 --interleave --verify 2>&1 | tee /tmp/smb-5-verify-il16.txt
   $S/smb-5 --synthetic 20000,12 --add-threads 8 --shuffle --verify 2>&1 | tee /tmp/smb-5-verify-20k.txt
   ```

Check: the three TSan runs print 0 warnings and `churn OK ... overlapped=<rounds>`; the three
`--verify` files end with `verify OK`.

### Step 4: invariants, comments, the TLA+ canary

1. `design_docs/invariants.csv`: append the `StackMapSections` row and amend HEAP_098 (texts under
   "Invariants and documentation").
2. `runtime/src/allocator/ThreadLocalHeap.cpp:1470-1471` (in `collectStackRootsFromStackMap`;
   find it by its text, "The one check per walk that the stack map is indexed"): the comment above
   `lookup()` becomes
   "The one check per walk that the stack map is indexed, and the one snapshot of its sections this
   walk pins (HEAP_098, HEAP_100); the frames below query it without repeating either." No code
   change.
3. `EcoJIT`'s `StackMapData` and its listener (`runtime/src/jit/EcoJIT.h:63-70`,
   `EcoJIT.cpp:245-270` in today's tree; 03 moves the lines) stay: sub-plan 05 changes them.
4. The canary. `StackMap.cpp`'s census text changes (`std::mutex`, `std::lock_guard`, new
   `std::atomic` members, `fetch_add`, `fetch_sub`, `memory_order_*` lines). Following
   `test/tla/README.md` "When it fires":
   1. `test/scripts/check-tla-manifest.sh .` shows the new 12-hex-digit prefix for
      `census runtime/src/allocator/StackMap.cpp` (model M1).
   2. Append to `test/tla/M1-snapshot-mark/AUDIT.md`:

      ```text
      ## 2026-MM-DD: the stack map holds several sections (plans/eco-run-jit-04-multi-section-stackmap.md) — census StackMap.cpp `<prefix>`

      Change: `StackMap` (runtime/src/allocator/StackMap.cpp) holds a set of sections. Each change
      (addSection, removeSection(s), parse) is made under a new writer lock and publishes an
      immutable snapshot through an atomic pointer; a snapshot of added sections is two immutable
      levels, built by the writer before the publishing store. A stack walk pins the snapshot it
      uses: an `entering` counter covers the three instructions from loading the pointer to
      incrementing the snapshot's pin count; a writer waits for `entering` to be 0 after each
      publish, and frees a retired snapshot only when its pins are 0. A parsed section's index is
      still built once, under call_once and a release-stored ready flag; an added section is
      indexed by the adding thread before it is published. None of this is collector state: the
      walk reads the same stack slots, in the same pauses, before any root is read (`root[r]`,
      `RootSlots`); no marker, sweeper, helper or gang reads the map; the new lock is a leaf no
      pause takes, and it is not a GCFork layer (HEAP_100). No atomic step, lock, shared location
      of a modelled protocol or memory order of the collector is added, removed or reordered.
      **Verdict: no model change needed.**
      ```
   3. `test/scripts/check-tla-manifest.sh . --update`, then `test/scripts/check-tla-manifest.sh .`
      exits 0.
5. `gc-heap-tsan` compiles every `runtime/src/allocator/*.cpp` except the Windows memory file and
   `StackUnwind.cpp` (`test/gc-heap-tsan/CMakeLists.txt:21-22`). Build it with g++ as its README says
   (`test/gc-heap-tsan/README.md:14-15`); build only, do not run (running it is part of the gate):

   ```bash
   cmake -S test/gc-heap-tsan -B build-heap-tsan -DCMAKE_CXX_COMPILER=g++ -G Ninja 2>&1 | tee /tmp/heap-tsan-cfg.txt
   cmake --build build-heap-tsan --target gc-heap-tsan 2>&1 | tee /tmp/heap-tsan-build.txt
   ```

   The build ends without an error.

Check:

```bash
test/scripts/check-tla-manifest.sh . 2>&1 | tee /tmp/tla-manifest-07.txt; echo "rc=${PIPESTATUS[0]}"
grep -c ';StackMapSections;' design_docs/invariants.csv
awk -F';' '$3=="StackMapSections" {print NF}' design_docs/invariants.csv
```

`rc=0`; the second command prints `1`; the third prints `6`.

### Step 5: measure once against the baseline

1. Use `$S/smb-4` and `$S/smb-5` of step 3.5 (rebuild them with the same commands if
   `StackMap.{hpp,cpp}` changed since). With load below 1.0, run each once:

   ```bash
   $S/smb-4 $B --verify 2>&1 | tee /tmp/smb-4.txt
   $S/smb-5 $B --verify 2>&1 | tee /tmp/smb-5-parse.txt                # parseInPlace path
   for n in 1 16 0 256; do $S/smb-5 $B --sections $n 2>&1 | tee /tmp/smb-5-s$n.txt; done
   $S/smb-5 $B --sections 2 --interleave 2>&1 | tee /tmp/smb-5-il2.txt
   $S/smb-5 $B --sections 16 --interleave 2>&1 | tee /tmp/smb-5-il16.txt
   $S/smb-5 --synthetic 1,240000 2>&1 | tee /tmp/smb-5-syn1.txt          # one section, same shape
   for n in 1000 20000 65536; do $S/smb-5 --synthetic $n,$((240000 / n)) 2>&1 | tee /tmp/smb-5-syn$n.txt; done
   $S/smb-5 --synthetic 20000,12 --add-threads 8 --shuffle 2>&1 | tee /tmp/smb-5-syn20000-t8.txt
   ```

2. V1, only if step 0.2 lowered the compiler: rebuild the runtime and lower the same MLIR with the
   new runtime, then 20 runs as step 0.4 into `$S/v1-new.txt`:

   ```bash
   cmake --build build --target EcoRuntimeStatic EcoEntryStatic eco-boot-native 2>&1 | tee /tmp/smb-07-boot-new.txt
   build/runtime/src/codegen/eco-boot-native $S/compiler.mlir -o $S/eco-new 2>&1 | tee -a /tmp/smb-07-boot-new.txt
   ```

   Otherwise V1 stays `not evaluated` (step 0.2).
3. Record everything in "Runs" and apply the acceptance thresholds. A missed threshold is
   investigated before the plan is marked done; do not rerun to get a better number.

### Step 6: record the plan's status

When steps 0-5 are done and their checks pass:

- This file's front matter: `status: partial`, `updated: <the day>`, and
  `remaining: "the full gate (full, run-aot-e2e, stress) on the user's go"`, plus `; compiler rows
  and V1 not evaluated (no bootstrap MLIR)` when step 0.2 took that branch. After the gate is green
  on the user's go (and, if they were owed, the compiler rows measured after a bootstrap the user
  ran): `status: done`, `updated: <that day>`, and delete the `remaining` line.
- `plans/eco-run-jit.md`, Part 4 table, row 04: append to the scope cell "Landed <date>." (or
  "Landed <date>; full gate owed." while `partial`). If a check failed and the work stopped, set
  `status: partial` with `remaining` naming the failed step, and say so in the row.

Check: `head -6 plans/eco-run-jit-04-multi-section-stackmap.md` shows the new status and date;
`grep -n '^| 04 ' plans/eco-run-jit.md` shows the note.

### Step 7: commit message

Write the message to `/work/commit.txt` (git runs on the host; append below a separator line if
the file already holds another message). Follow `GITSTYLE.md`: imperative subject of about 50-70
characters with no prefix, a blank line, a body hard-wrapped at 100 columns with one paragraph per
concern, present tense, exact names. **No tool or assistant attribution trailers** (no
`Co-Authored-By` naming an AI, no session link, no "Generated with" line). Suggested text (adjust
the numbers to "Runs"):

```
Let Elm::StackMap hold several stack map sections

Add StackMap::addSection, removeSection and removeSections, so a JIT that links code in many
small units can give the collector each unit's __LLVM_StackMaps section and take the sections
back before the memory is freed. An added section is indexed by the adding thread; a parsed one
is still indexed lazily by the first stack walk (HEAP_098). parse and parseInPlace still replace
everything with one section, so no caller changes.

Keep the sections in two immutable levels, a large shared base and a recent level of at most 256
sections that is merged into the base by a linear merge, so adding the n-th section costs a few
microseconds and a walk's lookup builds nothing. Size each section's table by its own records
instead of a 1024-slot floor. Lookups are correct for any placement of the code: sections whose
spans overlap form a cluster and every member whose span holds the address is probed; a return
address with records in two sections aborts the walk that meets it, and verifySections reports
such addresses on demand.

Publish every change as an immutable snapshot that a walk pins for its duration. A short
entering window, a few instructions per lookup, tells the writer when no reader can still pin a
retired snapshot, and removal waits only for walks that can see a removed section. A thread that
holds a StackMapLookup and removes a section aborts instead of hanging. globalStackMap() is now a
leaked instance, so a mutator collecting during exit never touches a destroyed map.

Add unit, death, scale (20,000 sections from 8 threads), concurrency and property tests, arm 5
of benchmarks/stackmap-bench.cpp with --sections, --synthetic, --add-threads, --interleave and
--churn (clean under ThreadSanitizer), and record the rules as HEAP_100 (StackMapSections).
Update the TLA+ census pin of StackMap.cpp with an M1 audit entry: no collector protocol changes.
```

Check: `grep -ciE 'co-authored-by|claude|generated with' /work/commit.txt` prints `0`.

## Tests

All new unit tests go into `test/allocator/StackMapTest.cpp`, registered in
`registerStackMapTests` (suite `StackMap`, target `test`). They reuse `SectionBuilder`,
`expectedRecords` and `locationsAt`. Build and run:

```bash
cmake --build build --target test 2>&1 | tee /tmp/stackmap-build.txt
build/test/test --filter StackMap 2>&1 | tee /tmp/stackmap.txt
grep -E "FAIL|passed|failed" /tmp/stackmap.txt
```

**Helpers** (new, in the test's anonymous namespace):

- `Blob fnBlob(std::vector<uint64_t> fnAddrs, int recsPerFn)`: one blob whose function `i` is at
  `fnAddrs[i]` with records at offsets `0x10 * (r + 1)`, `r < recsPerFn`, each with two `Indirect`
  locations. Its span is `[min addr + 0x10, max addr + 0x10 * recsPerFn + 1)`.
- `std::vector<std::vector<uint8_t>> unitSections(size_t n, size_t firstIndex, int recsPerFn)`:
  `n` serialized sections, section k holding one function at
  `0x7f0000000000 + (firstIndex + k) * 0x1000` with `recsPerFn` records (the shape of a lazy unit:
  disjoint, one block each).
- `runDeathChild(F f, std::string& err)`: a copy of `PlatformServicesTest.cpp:405-425` (fork, core
  limit 0, stderr to a pipe, run `f`, `_exit(0)`; the parent collects stderr and returns the wait
  status). `#if !defined(_WIN32)` only; the death cases are registered only on POSIX.
- `bool finishesWithin(std::function<void()> f, int seconds)`: runs `f` on a new thread that sets an
  `std::atomic<bool> done` when `f` returns; the caller polls `done` every 10 ms until the deadline;
  on success joins and returns true; on timeout **detaches** the thread and returns false. A test
  that would hang under a broken implementation fails instead (the detached thread is leaked; the
  binary still exits, because `main` returns).

**Cases** ("StackMap: ..." as registered):

| # | name | asserts |
|---|---|---|
| 1 | `addSection to an empty map` | id != 0; `numSections() == 1`; every record found with its locations; `numRecords`, `numFunctions` match |
| 2 | `sections added out of address order` | three sections at 0x30000, 0x10000, 0x20000, added in that order: every record found; gap, below-lowest and above-highest addresses not found; each section's `lo - 1` and `hi` not found |
| 3 | `16 and 256 disjoint sections` | `fnBlob` at stride 0x100000: every record found, every `ra + 2` not found, for both counts |
| 4 | `interleaved spans` | every section `fnBlob(..., 2)`. A: functions at 0x1000 and 0x3000; B: function at 0x2000 (inside A's span); C: functions at 0x2800 and 0x5000 (overlaps A and extends past it); D: function at 0x9000 (disjoint). Every record of every section found with its own locations; addresses between records and between clusters not found; `verifySections` true |
| 5 | `interleaved spans, every add order` | the four sections of case 4 added in all 24 orders (fresh map each): case 4's assertions hold every time |
| 6 | `a duplicate return address is reported by verifySections` | A as in case 4; E: one function at 0x1000 with one record at +0x10 (the same return address 0x1010 as A's first record). Both adds succeed (distinct bytes); `verifySections(&e)` is false and `e` contains `0x1010` and both ids; `removeSection(E)` then `verifySections` true |
| 7 | `a duplicate met by a lookup aborts` (POSIX) | in `runDeathChild`: A and E as in case 6, `lookup().find(0x1010)`. The child dies by SIGABRT; its stderr contains `[gc] FATAL: return address 0x1010` and `HEAP_100`. A second child does `find(0x3010)` (A only) and `_exit(0)`: exit status 0 |
| 8 | `the same bytes added twice are rejected` | second `addSection` of the same pointer and size returns 0, the error names the first id; `numSections() == 1`; the same bytes copied to another buffer are accepted (and then `verifySections` reports duplicates); after `removeSection` of the first, the first pointer may be added again |
| 9 | `malformed sections are rejected` | null; 15 bytes; version 2; `numFunctions` = 1000 in a 64-byte section: each returns 0 with a non-empty error; the map is unchanged |
| 10 | `parse indexes at the first lookup, addSection at add` | `parseInPlace(P)`, then change one record's instruction offset in P's buffer: the first lookup finds the record at the new return address (parse form indexes lazily). `addSection(S, Borrow)`, then change one of S's offsets: the record is still found at the old address and not at the new one (indexed at add) |
| 11 | `each section is indexed once` | add S1; change an S1 record's instruction offset in its borrowed buffer; add 300 more sections (crossing a merge, `kRecentMax` 256); lookup: every new section's records found, the S1 record still found at its old address |
| 12 | `an older lookup keeps its snapshot` | `L1 = lookup()`; add S2; `L1` finds S1's records and none of S2's; a new lookup finds both |
| 13 | `removeSection` | three sections; remove the middle: its records not found, the others' found; remove it again: false; remove 0 and an id never issued: false; a new add gets a new id |
| 14 | `removeSection waits for lookups that see the section` | add S1. Thread H: `L = lookup()`, sets `holding`, waits for `release` (atomic flags), destroys `L`. Main waits for `holding`; `std::atomic<bool> done`; `finishesWithin([&]{ removeSection(S1); done = true; }, 5)` is started on a helper thread *without* joining yet; main sleeps 100 ms, asserts `!done`; sets `release`; the helper's `finishesWithin` returns true; `done` |
| 15 | `removeSection does not wait for lookups that cannot see the section` | add S1. Thread H takes `L = lookup()` (sees S1 only) and holds it. Main adds S2, then `finishesWithin([&]{ TEST_ASSERT(removeSection(S2)); }, 5)` is true while H still holds `L`; then H releases |
| 16 | `removeSection by a thread holding a lookup aborts` (POSIX) | in `runDeathChild`: add S1, `L = lookup()`, `removeSection(S1)`: SIGABRT, stderr contains `holds a StackMapLookup`. Control child: destroy `L` first, then `removeSection`: exit 0 |
| 17 | `a failed index build leaves no pin and no section` | (a) `parse(P)`; `failNextIndexBuildForTesting()`; `lookup()` throws `std::bad_alloc` (caught); a second `lookup()` succeeds and finds P's records (`call_once` retried). (b) `failNextIndexBuildForTesting()`; `addSection(S)` returns 0 with an error containing `out of memory`; `numSections()` unchanged; adding S again succeeds; `finishesWithin([&]{ TEST_ASSERT(removeSection(id)); }, 5)` is true (it would hang if a failed call had kept a pin) |
| 18 | `Copy outlives the caller's bytes, Borrow reads them` | a copied section's refs stay valid after the caller's buffer is freed; a borrowed section's `rec.bytes()` lies in the caller's buffer |
| 19 | `parse replaces added sections` | add two; `parse(X)`: only X's records found; `removeSection` of the old ids false; `numSections() == 1`; the old pointers may be added again |
| 20 | `parseInPlace then addSection` | `parseInPlace(A)`, `addSection(B)` with disjoint addresses: both found; then `addSection(C)` with C's span inside A's: all found, `verifySections` true |
| 21 | `sections added and removed while others look up` | 1 writer, 4 readers, 200 rounds, as the benchmark's `--churn` (step 3.2) but on `SectionBuilder` sections: readers loop until the writer is done, each pass a fresh `lookup()`; the writer waits per round (5 s deadline) until a reader has seen the churn section's current generation, then removes it. Asserts: zero mismatches, no round timed out, every round overlapped. The whole case runs inside `finishesWithin(..., 60)` |
| 22 | `a section without records` | a blob with two functions and no records: add succeeds; `lookup().empty()` when alone; next to another section, that section's records found; removable |
| 23 | `20,000 sections added from 8 threads` (scale) | `unitSections(20000, 0, 3)`; 8 threads add sections k, k+8, ... at once (`Borrow`), each recording its ids; then: `numSections() == 20000`; all 60,000 records found with their locations; 20,000 addresses between the units not found; `verifySections` true; `numRecords() == 60000`; `removeSections` of all ids returns 20,000 and leaves `numSections() == 0`. Inside `finishesWithin(..., 60)` |
| 24 | `adds from several threads while walks run` (scale) | 4 adder threads add 5,000 `unitSections` each (disjoint index ranges); after each add an adder appends the id and its first return address to its own vector and publishes the count with a release store. 2 reader threads loop until the adders are done: `L = lookup()`, then for each adder read the count (acquire) and check that every published address up to it is found with its locations (a section whose add returned is visible to every later `lookup()`). Asserts: zero misses, zero mismatches, every reader made at least 12 passes. Inside `finishesWithin(..., 60)` |
| 25 | `removeSections removes from both levels at once` | add 300 sections (base holds 256 after the merge, recent 44); `removeSections` of 10 ids from base, 10 from recent, 1 unknown id and 1 id twice: returns 20; their records not found, the others' found; `numSections() == 280`; one more add and a lookup work |
| 26 | `the add form's lookup builds nothing` | add 5,000 `unitSections`; time 10,000 `lookup()` calls: the mean is below 1 µs; then five times: add one section and time the very next `lookup()`; the smallest of the five is below 50 µs (the first draft's rebuild of 5,000 entries took 0.5 ms; taking the smallest of five keeps a preempted run from failing the case) |
| P2 | `random section sets with interleaved spans (property)` | `Testing::rcCheck`: 1-600 sections (so some runs cross a merge); function addresses drawn from one shared pool of distinct addresses dealt to sections at random (so spans interleave), so return addresses are globally distinct; random add order; a random half removed, by `removeSection` or in one `removeSections` call (chosen at random); every live record found with its locations, every removed one not found, random probes agree with a `std::map` model; `verifySections` true |

Existing cases that must still pass unchanged: all 15 of today's `StackMap` cases (step 1 runs them
before any new code), including `testConcurrentFirstLookup` and the property test.

**Why the concurrency tests can neither hang nor pass vacuously:** every wait that a broken
implementation could make endless is under `finishesWithin` (cases 14, 15, 17, 21, 23, 24) or a 5 s
per-round deadline (21), and fails rather than hangs; case 14 checks the wait really happened
(`!done` after 100 ms with the lookup held); case 21 and the benchmark's `--churn` require every
round to overlap a reader that saw the churned section; case 24 requires a minimum number of reader
passes during the adds.

**Other suites that must stay green** (run once at the end):

- `build/test/test --filter StackUnwind`;
- `build/test/test --filter codegen` (the JIT fixtures, which collect inside compiled frames
  through EcoRunner's and `ecoc`'s `parse` path; 02 step 4 uses the same check), run after the
  `StackMap` run, never at the same time;
- the benchmark `--verify` runs and the three TSan `--churn` runs (step 3.4);
- `test/scripts/check-tla-manifest.sh .`;
- `gc-heap-tsan` builds (step 4.5);
- the `dev` preset compiles `StackMap.cpp` (step 1 check);
- on the user's go only (index "Rules"): the `full` gate (the JIT E2E programs collect through
  `EcoRunner`'s `parse` path), `run-aot-e2e` (native programs, `parseInPlace`), `stress`, and at the
  end of the series `ECO_HEAP_VALIDATE`.

## Acceptance criteria

- [ ] `StackMap::addSection`, `removeSection`, `removeSections`, `numSections`, `verifySections`,
      `Ownership`, `SectionId` exist with the signatures of "Depends on / provides" (M2).
- [ ] No caller of `parse`/`parseInPlace` changes (the `installStackMap` hooks in `eco_entry.cpp`,
      `eco_embed.cpp`, `EcoRunner.cpp` and `ecoc.cpp`); `ThreadLocalHeap.cpp` changes only in a
      comment.
- [ ] `build/test/test --filter codegen` passes.
- [ ] `build/test/test --filter StackMap`: today's 15 cases and the 27 new ones pass (the two death
      cases are POSIX-only).
- [ ] `build/test/test --filter StackUnwind` passes.
- [ ] The three TSan benchmark runs: 0 warnings, `churn OK` with `overlapped` equal to `rounds`.
- [ ] Benchmark `--verify` OK for arm 4, arm 5 with `parseInPlace`, arm 5 `--sections 0`, arm 5
      `--sections 16 --interleave`, and arm 5 `--synthetic 20000,12 --add-threads 8 --shuffle`.
- [ ] Single section (arm 4 and arm 5 without `--sections`, against step 0 on the same binary):
      `parse_us` <= 5; `first_query_us` within +10 %; `hit_ns` and `miss_ns` within +5 % or +5 ns,
      whichever is larger.
- [ ] `lookup_ns` (per walk) <= 80 ns at every section count measured (1 to 65,536).
- [ ] Disjoint sections (arm 5): `--sections 16` and `--sections 0` hit and miss each at most 60 ns
      above the single-section numbers; `--sections 256` recorded.
- [ ] **Scale** (arm 5, `--synthetic 20000,12` against `--synthetic 1,240000`): `hit_ns` and
      `miss_ns` at most 150 ns above the single-section numbers; `add_mean_us` <= 20;
      `add_max_us` <= 5,000 (one thread); `heap_per_section` <= 2,000 bytes; with
      `--add-threads 8 --shuffle`, `add_us` (all adds, wall) <= 1,000,000. `--synthetic 1000,240`
      and `--synthetic 65536,3` recorded. (Spike: 187 / 103 ns against 85 / 25, 3.7 µs mean,
      0.79 ms worst, 803 bytes, 138 ms with 8 threads.)
- [ ] Interleaved (arm 5 `--interleave`, 2 and 16 sections): recorded, no threshold (the overlap path
      is a fallback; 05 avoids it with one block per unit).
- [ ] V1 (`--version`, 20 runs): median wall within 1 ms and median max RSS within 1 MB of the
      baseline binary's; or `not evaluated` in "Runs" because no bootstrap MLIR existed (step 0.2),
      which keeps the plan `partial`.
- [ ] The `;StackMapSections;` row is in `design_docs/invariants.csv` and HEAP_098 is amended.
- [ ] `test/scripts/check-tla-manifest.sh .` exits 0, with the M1 AUDIT.md entry quoting the new
      census prefix.
- [ ] The step 1 grep finds no census-regex line in `StackMap.hpp` outside `//` comments.
- [ ] This file's front matter and the index row 04 updated (step 6), and "Runs" filled in.
- [ ] `/work/commit.txt` holds the message, with no attribution trailer (step 7).

## Invariants and documentation

**Rows that constrain this work:** HEAP_098 (lazy index, no read at parse), HEAP_007 (one mutator;
the fork contract), HEAP_020 (stack-map roots go to `StackMapRoots`; not touched), HEAP_053
(thread-local state in collection code; the new `thread_local` is stack-map bookkeeping, not heap
state), HEAP_096 (the walk starts at the transition frame; unchanged), HEAP_SNAPSHOT_002 (roots,
stack-map slots included, are read only at the t0 snapshot; unchanged), CGEN_073 (the walk is
CFI-driven; unchanged). HEAP_104 (`ProgramStartOrder`, sub-plan 02) orders the `installStackMap`
step that calls `parse`/`parseInPlace`. HEAP_102 (`JitLazyResolve`, 05, contract section 5) will
cite this row for M33f's "stack map section added" step.

**New row** (id per M1: HEAP_100; if it is taken when this lands, use the next free HEAP_ number and
update every `HEAP_100` in this plan, the abort messages and the comments; acceptance greps for the
name). Six `;`-separated fields; no `;` inside a field; the source field lists paths separated by
`, ` as HEAP_098's does:

```text
HEAP_100;Runtime_Heap;StackMapSections;tested;STACK MAP SECTIONS (added 2026-MM-DD via plans/eco-run-jit-04-multi-section-stackmap.md). Elm::StackMap holds a set of __LLVM_StackMaps sections, each with its own load base, copied (StackMap::Ownership::Copy) or borrowed (Ownership::Borrow: the bytes stay valid and unchanged until the section is removed, the next parse or parseInPlace, or the map's destruction). Parse and parseInPlace replace the whole set with one section, read only its first header, and leave its index to the first lookup (HEAP_098). AddSection checks the first header and the first blob's function count, rejects malformed input and bytes already added, and indexes the section on the calling thread before publishing it, so no collection pause indexes an added section. Each section's table is sized by its own records. Added sections are kept in two immutable levels, a shared base and a recent level of at most 256 sections that a linear merge folds into the base, so an add costs O(log n) amortized and lookup() builds nothing. Spans of return addresses of different sections may overlap or interleave: lookups stay correct, sections whose spans overlap form a cluster and every member whose span contains an address is probed, so with one section or disjoint spans a frame costs one binary search and one probe. The only fatal condition is one return address with records in two sections: a walk that meets it aborts with '[gc] FATAL: return address ... (HEAP_100)', and verifySections reports every such address without aborting. AddSection, removeSection and removeSections may run on any thread, concurrently with each other (one writer lock, a leaf no GC pause takes) and with lookups: every change publishes an immutable snapshot. A StackMapLookup pins the one snapshot it took for its whole life (one per stack walk), through a three-instruction entering window the writer drains after each publish, so a writer never waits for a mutator that is outside lookup() (a mutator parked in the JIT resolver included). StackMapLookup::find writes nothing, lookup() and the lookup's destructor update the pin count. A retired snapshot is freed only when its pins are 0. A JIT calls addSection for a unit's relocated section after the link and before any code of that unit can be reached (before the stores that make its functions reachable, its unwind data may be registered first), so a walk never meets a frame whose section is missing from its snapshot, and a link that fails and gives its memory back has added no section. Removal returns once no lookup pins a snapshot that names a removed section (lookups taken after it never delay it). Its caller guarantees that no frame of that code is on any stack and that the code cannot be entered again, and may free borrowed bytes once it returns, and a host that frees many units removes them with one removeSections call. A thread that holds any StackMapLookup and removes a section aborts (a thread-local count of held lookups, stack-map bookkeeping and not heap state under HEAP_053). A JIT host never calls parse or parseInPlace after adding sections. The writer lock is not a GCFork layer: only JIT hosts take it after start-up, a process must not fork while a thread is inside addSection, removeSection, removeSections, parse or parseInPlace, and a forked child must not add or remove sections.;runtime/src/allocator/StackMap.hpp, runtime/src/allocator/StackMap.cpp, test/allocator/StackMapTest.cpp, benchmarks/stackmap-bench.cpp, HEAP_098
```

**HEAP_098 amendments** (replace these phrases in its description):

| today | becomes |
|---|---|
| `StackMap::lookup builds the index (return address to the record's byte offset, open addressing, at most half full) once per parse` | `StackMap::lookup builds the index of a parsed section (return address to the record's byte offset, open addressing, at most half full) once per parse; a section given to addSection is indexed by addSection (HEAP_100)` |
| `lookups write nothing` | `StackMapLookup::find writes nothing, and lookup() and the lookup's destructor update only the pin count of the snapshot (HEAP_100)` |
| `valid until the next parse` | `valid until its section is removed (HEAP_100), the next parse, or the map's destruction` |
| `parse and parseInPlace must not run concurrently with any lookup.` | `parse and parseInPlace must not run concurrently with any lookup, addSection or removal.` |

**Comments to update** (steps 1 and 4): `StackMap.hpp` file header and the class comments of
`StackMapRecordRef`, `StackMapLookup`, `StackMap`; `ThreadLocalHeap.cpp:1470-1471`; the comment
block of `benchmarks/stackmap-bench.cpp:1-22`; the comment of `reserveFor`.

**Documents.** `design_docs/theory/backend/native-drivers.md:88` and
`design_docs/theory/runtime/runtime.md:55` become true for several units only when sub-plan 05
lands; 05 updates them.

## Risks and fallbacks

| risk | how it shows | what to do |
|---|---|---|
| The per-walk pin costs more than expected on arm64 | `lookup_ns` above 80 ns | Accept up to about 200 ns (at 1,800 walks, under 0.4 ms per run). No cheaper safe scheme without a grace period exists for the first writer |
| The binary search costs too much per frame at tens of thousands of sections | the scale row over its threshold, or 08's walk statistic in a lazy compiler run dominated by the map | A page table keyed by `(ra - slab base) >> 16` giving each page's first cluster (the slab is at most 2 GiB, so at most 32,768 entries of 4 bytes, rebuilt for the touched pages at each publish); or a one-entry "last cluster" cache in `StackMapLookup` (private to one walk). Measure before adopting either |
| The merge pause (linear in the base level) is too long on a mutator's critical path | `add_max_us` over 5,000 at 20,000 sections, or 05's per-unit pause statistic | Lower `kRecentMax` (the merge happens more often, each the same cost) or merge on the writer into a level built outside the lock (the merge reads only immutable levels) and publish it with a second short lock |
| Spans overlap in practice (a memory manager without one block per unit, or hole reuse) | `--interleave` numbers; slower walks in 05's measurements | Correct either way (M3). 05 loads each unit as one block in the slab (M19); 11 gets one allocation per graph |
| A host adds a section after code of its unit can be reached (contract item 1 broken) | a frame whose section is not yet in the map: missed roots, heap corruption in tests that collect early | Not this plan's code. 05 adds the section in `EcoJIT::linkObject` step 3, after the link and before the slot stores; 11's JITLink branch keeps that same step (it records the section in a link-graph pass and adds it after the lookup returns) |
| `call_once` does not retry after an exception | a second `lookup()` after a failed parse-form index build hangs | Spike (`/tmp/claude-1000/s/431616078055/scratchpad/jit-series/final/07/once.cpp`, 2026-12-15): clang++ 14 with libstdc++ 12 retries (glibc); a g++ `-fsanitize=thread` build hangs on the retry. So case 17 runs only in `build/test/test` (no TSan), and no TSan run injects a failure. Today's code already relies on the retry (`StackMap.cpp:233-235`). In the add form a failed index build is reported by `addSection` and the section is never published |
| A stale section (memory freed without removal) and new code at the same addresses | `[gc] FATAL: return address ... in sections a and b` | That is the intended report of a caller bug; fix the caller's teardown path |
| Removal waits long | teardown slow | It waits only for walks pinned on snapshots naming a removed section, each bounded by one walk; a thread holding a lookup aborts instead of hanging; a teardown removes all its sections in one call |
| A forked child publishes | a spin forever in the grace step | Forbidden by HEAP_100; JIT hosts do not fork |
| The census change is judged to need a model change | review of the AUDIT entry | The protocol is a reader-pinned publish with no interaction with a modelled collector step; if a reviewer disagrees, a small model (writer, readers, reclaimer) is the fallback, outside this plan |
| `Borrow` of JIT memory that the JIT later rewrites | wrong records after a relink | The contract says unchanged; units are never relinked (M33f); a later tiering series that re-lowers a function links new code with a new section |

## Contract changes

1. **`StackMap::removeSections(const SectionId* ids, size_t count) -> size_t`** is added to the API
   of M2 (index 3.5, "multi-section stack map"). Reason: an engine with thousands of units removes
   them all at teardown, and one `removeSection` per unit costs O(n^2). `removeSection` stays, as
   M2 names it. 05 should use `removeSections` once per engine teardown.
2. **An added section is indexed by `addSection`, on the calling thread** (not lazily by the first
   walk). HEAP_098's laziness stays for `parse`/`parseInPlace`. The index's 3.5 row and any text that
   says "each section is indexed lazily by the first walk" should say this instead. It makes 05's
   `addSection` call cost the section's indexing (µs per unit, on the compile thread, before the
   slots are stored), which 05's per-unit publish time includes.
3. Index 3.6's sentence on sections (added before their code can run, removed only when no frame of
   it can exist, never replaced by `parse` afterwards, HEAP_100) holds; for the lazy engine "before
   their code can run" is M33f's "before the slot stores", and `eco-run` never removes.
4. **M33f's relative order of "stack map section added" and "unwind data registered" is not
   observable** (nothing points into the unit before the slot stores), so HEAP_100 item 1 requires
   only "after relocation, before any code of the unit is reachable". 05 Design 9 registers unwind
   data first; this plan's text and row say so. The index's statement of M33f should list the two
   steps as unordered.

## Open questions for the master

None. (Closed: the writer lock is a plain leaf lock, not a `GCFork` layer, with the fork limit in
HEAP_100; ruled by the master, M35.)

(The JIT's ownership mode is 05's choice: `Ownership::Borrow` of the loaded section in slab memory.
Both modes stay supported.)

## Runs

### Scale spike (2026-12-15, this round)

Code: `/tmp/claude-1000/s/431616078055/scratchpad/jit-series/lazy/07/scale.cpp`, built with
`clang++ -std=c++20 -O2 -g -pthread`; results in `run-asc.txt` (table floor 1024) and
`run-mincap8.txt` (floor 8) beside it. Input: the `.llvm_stackmaps` of `eco-compiler-boot-2`
(2026-12-12; 231,702 records, 67,646 functions), function addresses synthesised densely in file
order, cut into n units of consecutive functions, one section per unit. "A" re-implements the first
draft (copy of the section list per add, snapshot sorted and swept at the first lookup after a
change); "B" the amended design (index at add, two levels, `kRecentMax` 256, linear merge). Hits are
1,048,576 random record addresses reading every location's offset; misses are those addresses + 1;
"outside" is 0x1000. Machine shared, load 0.7-1.4.

| n | records/section | design | adds total (ms) | add mean / max (µs) | first walk after the last change | `lookup()` (ns) | hit / miss / outside (ns) | heap per section (B) |
|---|---|---|---|---|---|---|---|---|
| 1 | 231,702 | A / B | 0 / 4.3 | - | 5.6 ms (A), 0 (B) | 20 / 17 | 83 / 24 / 2.3 (A), 90 / 28 / 2.0 (B) | 8.4 MB |
| 100 | 2,317 | B | 2.3 | 23 / 65 | 0 | 17 | 120 / 55 / 2.1 | 109,808 |
| 1,000 | 231.7 | B | 4.7 | 4.8 / 32 | 0 | 17 | 134 / 70 / 1.9 | 11,252 |
| 5,000 | 46.3 | A | 54 | 10.8 / 42 | 6.8 ms | 20 | 168 / 91 / 2.8 | 2,373 |
| 5,000 | 46.3 | B | 15 | 3.0 / 222 | 0 | 17 | 159 / 88 / 2.7 | 2,363 |
| 20,000 | 11.6 | A | 1,450 | 72 / 300 | 10.5 ms (2.4 ms after one more add) | 22 | 195 / 105 / 3.1 | 809 |
| 20,000 | 11.6 | B | 75 | 3.7 / 788 (merge max 0.64 ms, 77 merges) | 0 | 17 | 187 / 103 / 2.3 | 803 |
| 20,000, 8 threads, shuffled | 11.6 | A | 2,640 | 132 / 1,437,068 | 15 ms | 20 | 216 / 104 / 2.5 | 808 |
| 20,000, 8 threads, shuffled | 11.6 | B | 138 | 6.9 / 8,107 (merge max 1.0 ms) | 0 | 17 | 225 / 148 / 2.2 | 803 |
| 20,000, `kRecentMax` 64 | 11.6 | B | 82 | 4.1 / 579 (merge max 0.51 ms, 307 merges) | 0 | 17 | 163 / 104 / 2.2 | 802 |
| 65,646 | 3.5 | A | 24,817 | 378 / 1,582 | 21.8 ms (11.9 ms after one more add) | 20 | 221 / 120 / 3.0 | 528 |
| 65,646 | 3.5 | B | 390 | 5.9 / 2,358 (merge max 2.1 ms, 255 merges) | 0 | 17 | 222 / 125 / 2.0 | 484 |
| 20,000, floor 1024 | 11.6 | B | 209 | 10.5 / 1,382 | 0 | 17 | 222 / 89 / 2.5 | 16,685 |
| 65,646, floor 1024 | 3.5 | B | 880 | 13.4 / 3,226 | 0 | 17 | 257 / 113 / 2.4 | 16,662 |

Every run verified every record (`verify_bad=0`, `dups=0`).

### Earlier spike (2026-12-14, non-overlapping layouts, `04/spike/multisec.cpp`)

The same search and probe as clusters of one member each, on the same binary (about ±10 ns of
noise): today's code 98-118 / 19-22 ns (hit / miss); 1 section 105-110 / 20-21; 16 sections
120-136 / 43-45; 256 sections 143-171 / 62-66; 4,096 sections 170-246 / 57-67; outside every span
0.7-1.4 ns. The flattened `Entry` was 8-30 ns faster on hits than pointers to per-section indexes.

### Implementation runs (2026-12-16, devbox-i5-12600h, 12 cores)

**Inputs (step 0.2).** No bootstrap MLIR (`build/compiler/build-kernel/bin/eco-compiler-boot.mlir`
absent) and no AOT E2E executables in this tree (`build/test/aot-e2e/` holds no `aot-bin`), so `B`
is the largest stack map found elsewhere on the machine: the `.llvm_stackmaps` of a compiler binary
left by an earlier session (`/tmp/jvm6/W0/baseline-tools/bin/eco-native`, 34,883,968-byte section,
232,182 distinct records, 67,814 functions, 48 blobs, every function address non-zero, so
`synthetic addresses: no`), copied into a minimal ELF `/tmp/ecorun/04/compiler-sm.elf` holding only
that section. `BIN` (TSan runs) is the 67,816-byte section of `/tmp/jvm5/eq2/fx2/eqtyped-native`
(`/tmp/ecorun/04/small.elf`, 366 records). V1 is **not evaluated**: it needs the compiler re-lowered
by the new runtime from its MLIR, which only a bootstrap writes.

**Baseline (step 0.3, today's code, load 0.60):** arm 4 on `B`: `parse_us=0.9`,
`first_query_us=10953.0`, `hit_ns=125.58`, `miss_ns=12.37`, `verify OK`.

**After (step 5, load 0.95 to 0.96, one run each, final code):**

| run | parse_us | first_query_us | add_us / mean / max | hit_ns | miss_ns | outside_ns | lookup_ns | heap/section (B) |
|---|---|---|---|---|---|---|---|---|
| arm 4, parse | 3.1 | 11,299.5 | - | 122.37 | 13.28 | - | - | - |
| arm 5, parse | 6.2 | 11,142.8 | - | 121.98 | 13.21 | 1.44 | 22.17 | - |
| arm 5 `--sections 1` | - | 0.60 | 8,139 / 7,786 / 7,786 | 117.54 | 13.42 | 1.46 | 22.45 | 8,392,048 |
| arm 5 `--sections 16` | - | 0.54 | 8,566 / 513 / 685 | 176.86 | 25.87 | 1.45 | 22.38 | 541,186 |
| arm 5 `--sections 0` (48 blobs) | - | 0.75 | 7,736 / 159 / 220 | 202.26 | 25.56 | 1.44 | 22.31 | 236,597 |
| arm 5 `--sections 256` | - | 0.53 | 8,648 / 33 / 132 | 198.51 | 28.62 | 1.44 | 22.39 | 42,702 |
| arm 5 `--sections 2 --interleave` | - | 0.40 | 8,587 / 4,106 / 4,357 | 122.01 | 30.61 | 1.41 | 22.35 | 4,196,160 |
| arm 5 `--sections 16 --interleave` | - | 0.62 | 8,772 / 524 / 789 | 345.82 | 197.88 | 1.44 | 22.17 | 557,548 |
| `--synthetic 1,240000` | - | 0.66 | 7,098 / 6,170 / 6,170 | 32.57 | 14.48 | 1.44 | 22.26 | 8,392,160 |
| `--synthetic 1000,240` | - | 0.83 | 11,284 / 10.60 / 207 | 93.89 | 40.59 | 1.45 | 22.40 | 8,525 |
| `--synthetic 20000,12` | - | 0.69 | 88,989 / 4.38 / 712 | 144.57 | 64.51 | 1.41 | 22.46 | 851 |
| `--synthetic 65536,3` | - | 0.65 | 495,132 / 7.52 / 2,804 | 186.64 | 91.67 | 1.46 | 22.19 | 452 |
| `--synthetic 20000,12 --add-threads 8 --shuffle` | - | 0.53 | 221,973 / 80.57 / 15,903 | 159.84 | 74.20 | 1.43 | 22.44 | 852 |

Outputs: `/tmp/ecorun/04/m/` (final), `/tmp/ecorun/04/m-pre-cmov/` (the same set before the
cluster search used a conditional move, As built 4).

**Thresholds:**

| rule | result |
|---|---|
| arm 4 single section: parse_us <= 5, first_query +10 %, hit/miss +5 % or +5 ns | pass (3.1; +3.2 %; -2.6 %; +0.9 ns) |
| arm 5 single section, same | **parse_us fails** (6.2); first_query +1.7 %, hit -2.9 %, miss +0.8 ns pass |
| lookup_ns <= 80 at every count | pass (22.2-22.5) |
| `--sections 16` hit and miss <= single + 60 ns | pass (+54.9, +12.7) |
| `--sections 0` hit and miss <= single + 60 ns | **hit fails** (+80.3); miss pass (+12.4) |
| scale, 20,000 against 1: hit/miss <= +150 ns, add_mean <= 20, add_max <= 5,000, heap <= 2,000, 8 threads add_us <= 1,000,000 | pass (+112.0, +50.0, 4.38, 712, 851, 221,973) |
| V1 | not evaluated (no bootstrap MLIR) |

**Diagnosis of the two misses.** `parse_us` is one sample of a call made once per process: the
same StackMap code gave 3.1 µs in the arm 4 binary and 6.2 µs in the arm 5 one; the parse now
allocates its section and snapshot and takes the writer lock in a cold process. It is microseconds
against the 11 ms index build. The `--sections 0` hit cost is mostly transparent huge pages
(`/sys/kernel/mm/transparent_hugepage/enabled` is `always` here): the single section's one 8 MB
table and the 34 MB section buffer are huge-page backed, the 48 per-section tables are not. With
THP disabled for the process (`prctl(PR_SET_THP_DISABLE)` wrapper, by hand, load 0.44) the
single-section hit is 181.9 ns and `--sections 0` 201.2 ns (+19 ns). The benchmark probes random
records, a cold-cache upper bound; real walks revisit return addresses.

**Tests and checks (final code, each run once):** `build/test/test --filter StackMap` 43/43 (15
old cases, 27 new, and the E2E program `RootStackMapNTest` that the filter also matches); P2 at
`-n 200` passed 200 (by hand); `--filter StackUnwind` 2/2; `--filter codegen` 516/516; `--filter
elm` 1933/1933; `--filter eco-` 668/668; `build/test/stress-test -n 10` 115/115. TSan (g++): the
three `--churn` runs 0 warnings, `churn OK rounds=1000 overlapped=1000` each. `--verify` OK for arm
4, arm 5 parse, `--sections 0`, `--sections 16 --interleave`, `--synthetic 20000,12 --add-threads 8
--shuffle`. `gc-heap-tsan` builds (in `/tmp/ecorun/04/build-heap-tsan`). `ECO_GC_DEBUG=1` compile
clean. Canary: rc 0 after the AUDIT entries.

## As built (2026-12-16)

1. **No test hook in shipped code** (step 2.8 not built). The index's M8 forbids test hooks in
   shipped code, so `failNextIndexBuildForTesting` does not exist. Case 17 provokes the failure
   instead: in a forked child, `RLIMIT_AS` is lowered to the current size + 1 GiB and the first
   blob's header claims 2^28 records (a 16 GiB table), so the table allocation fails whatever the
   overcommit policy; the borrowed header is then repaired and the section added again. Linux
   only.
2. **Case 17 (a) not tested; the add form does not index under `call_once`.** In `build/test/test`
   an exception thrown through `std::call_once` crashes (SIGSEGV in LLVM libunwind's
   `unw_get_reg`, called from libgcc_s's `_Unwind_Resume`, while unwinding glibc's
   `pthread_once` frame; gdb backtrace in `/tmp/ecorun/04/dbg/gdb.txt`): the binary links LLVM's
   libunwind beside libgcc_s. So the parse form's retry after a failed build, which today's code
   already relies on (HEAP_098), cannot be exercised there, and `addSection` indexes the new
   section with a direct `buildIndex` call (the section is not shared yet) and then stores `ready`
   with release, so its `out of memory` path never throws through `call_once`. The parse form is
   unchanged. Relevant to 08 (private unwinder).
3. **The duplicate-bytes check remembers borrowed sections only.** A copied section's caller may
   free its buffer as soon as `addSection` returns, and a later section built at the same address
   was refused as "already section 1" (case 18 found it). Borrowed bytes stay valid until their
   section is removed, so their address cannot be another live section's. A parsed section that
   becomes the base on the first add is remembered too when it was borrowed (`parseInPlace`).
4. **The cluster search uses a conditional move.** clang 14 turns the select of the binary search
   into a branch (`__builtin_unpredictable` does not stop it); on random addresses the branch
   mispredicts. An x86-64 `cmovbe` (inline asm, `selectIfAtMost`; plain C++ elsewhere) cut
   `--sections 0` misses from 40.1 to 25.6 ns; hits were unchanged (THP, above).
5. **`replaceAll` publishes through `publishLocked`,** so a parse also runs the grace step
   (immediate when the contract holds) instead of storing null without one. `publishLocked`
   reserves its one allocation first, and `addSection` updates its bookkeeping only after
   everything that can throw, so a `std::bad_alloc` leaves the map unchanged.
6. **`recent` merges at 257 sections** (`> kRecentMax`, as the plan's code says), so after 300
   adds base holds 257 and recent 43 (case 25's comment; its assertions do not depend on it).
7. **Case 24 paces the adders**: every 400 adds each adder waits (10 s deadline) until every
   reader has finished two more passes, so the readers' at-least-12 passes overlap the adds by
   construction (without it 20,000 adds finish before a reader's first passes).
8. **`--churn` churns the last 300 sections when there are more than 400**, removed in one
   `removeSections` and re-added one by one, so each round of the TSan scale run crosses a merge
   while readers walk; one section otherwise.
9. **P2 draws its shape at full size** (`rc::gen::resize(kNominalSize, ...)`): `inRange` scales
   with the generation size, which at small sizes dealt every function to section 0.
10. **Benchmark input.** `B` is a compiler binary's section from another session's scratch, not an
    AOT E2E executable (none in this tree); Runs says which. Arm 5 also prints `outside_ns` and
    `lookup_ns` on the parse path, and removes every section at the end with `removeSections`.
11. **Canary.** Besides `StackMap.cpp`, the canary was already firing on two pins sub-plan 02 left
    unaudited (`RuntimeExports.cpp`'s guest-argv mutex, M1; `F.atexit` moved to
    `ProgramStart.cpp`, M6). Both were investigated and audited here (no model change), so
    `--update` could run.
12. Each section's `ECO_GC_DEBUG` dump prints `section <id>`; an added section is indexed before
    its id exists and prints `section 0`.

### Review fixes (2026-12-16)

An independent review (`/tmp/ecorun/04-review/REVIEW.md`) found one bug and several hardening
gaps. Each claim was checked against the code first; all held. Findings 1 and 5 were exposed by
failing tests before the fix (`/tmp/ecorun/04-fix/prefix-finding{1,5}.txt`).

1. **`parseInPlace(p, n)` then `addSection(p, n, Borrow)` was accepted** (finding 1; the
   duplicate-bytes check ran before the first add remembered the parsed section). `replaceAll`
   now remembers a borrowed parsed section itself, building the new `byCallerData` aside and
   swapping it in only once nothing more can throw (a `std::bad_alloc` in a parse used to leave it
   cleared). The registration at conversion time is gone. Case 27.
2. **An add at a borrowed section's address with another size** (finding 5) overwrote that
   section's `byCallerData` entry, and the catch path erased a pre-existing entry. Any add whose
   address is that of a live borrowed section is now refused, whatever the two sizes (the bytes
   are a prefix or an extension of the section, so their records would be in two sections); the
   insertion is then always new and the catch path is gone. Contract change, in the header and
   HEAP_100: "same pointer and size" becomes "same address". Case 28.
3. **A moved-from lookup answered `find`** (finding 2). The move constructor empties the source's
   span. Case 29.
4. **A lookup holder adding a section could deadlock with a removal waiting for its lookup**
   (finding 3). Not fixed by the abort the review proposed: case 12 holds a lookup across an add on
   the same thread, the header allowed it, and the abort would have made that legal pattern fatal.
   Instead `removeSections` publishes under the writer lock as before and then waits with the
   lock released, taking it only for each poll of the retired list, so the deadlock cannot occur
   and the header's "`addSection` never waits for a mutator outside `lookup()`" is true. A pinned
   snapshot is never freed, so it stays in the list for the poll, and no later snapshot names a
   removed id. Case 30 (a forked child with a 20 s alarm). `replaceAll` needs nothing: it never
   waits for pins.
5. **A lookup destroyed on another thread** corrupted both threads' counts (finding 4). A lookup
   keeps the address of its taking thread's `t_lookupsHeld`; the destructor compares it with the
   current thread's and aborts with `[gc] FATAL: a StackMapLookup was destroyed on a thread other
   than the one that took it (HEAP_100)`. One compare of a thread-pointer-relative address per
   walk, so it is checked in every build. Case 31.
6. **Tests.** Case 32: 257 sections (merged into the base) and a copy of one at another address
   (recent); `verifySections` reports it through its cross-level branch and a walk aborts in
   `findInLevels`. Case 26 no longer asserts absolute times (mean < 1 us, best < 50 us), which a
   sanitizer or a loaded machine could break: it compares the 5,000-section map with a one-section
   map measured the same way (minimum over 20 batches of 500 lookups, and over 20 first lookups
   after an add), and fails when the large map is more than 100 times slower (50 ns floors), which
   any rebuild of the level would be. It still checks every lookup non-empty, and now also that
   each first lookup after an add finds the new section.
7. **Nits.** `insertRecord` asserts its address is not 2^64 - 1 (the span would wrap to empty);
   `addSection` reports `out of memory copying the section` for a failed copy, apart from
   indexing; `State::current` (with `entering`) and `State::writer` are `alignas(64)`, so writers do
   not take the line every `lookup()` writes. The canary fired on the census of StackMap.cpp (the
   `alignas` lines and the new `lock_guard`); M1's AUDIT.md has the entry (no model change: the map
   is no collector state), then `--update`.
8. **Left as documented limitations** (findings 6 and 7): a comment at `publishLocked`'s grace
   loop says the single `entering` counter assumes one mutator and how an epoch pair would bound
   the wait; a comment at the conversion's `ensureIndexed` and the header's `addSection` say a
   `std::bad_alloc` from indexing a not-yet-indexed parsed section goes through `call_once`, with
   HEAP_098's exposure.
