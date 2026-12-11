---
status: partial
updated: 2026-12-11
remaining: "the ECO_HEAP_VALIDATE suite (on the user's go); the user's decision on what to do with PR #41 (push to its branch, a new PR, or merge locally)"
---

# Lazy, in-place stack map index (PR #41, reworked)

## Goal

At startup, every native eco program and every embedded eco module (shared library, Node addon) decodes
its whole `__LLVM_StackMaps` section into an `unordered_map` of records, each holding a heap vector of
locations. For the compiler's own binary that is 231,702 records and 2,224,984 locations
(34.8 MB section, measured 2026-12-11 on `build/compiler/build-kernel/bin/eco`). That work is paid
before `main` runs, even by `eco --version`, which never collects.

PR #41 (`sjalq`, branch `perf/lazy-stackmap-index`, head `02aaa2adfa`, one commit) defers that work:
`parseInPlace` only remembers where the section is, an open-addressing index (return address → byte
offset of the record) is built on the first query, and `findRecord` decodes the one record it finds
into a `thread_local` scratch record. The author measured `eco --version` at 70.0 → 13.6 ms (Apple M4).

This plan takes the PR and finishes it:

1. pull it and rebase it onto `main`;
2. fix its placement and consistency problems;
3. make the lazy index build thread-safe;
4. stop decoding records at all: lookups return a view into the section.

**The end state.** Startup does no stack map work. The first stack walk builds the index once. After that,
each frame lookup is a hash probe and each location is read straight from the mapped section, so a GC
does no stack map work beyond what today's eager version does (one probe per frame, one read per
location). No record is ever decoded or allocated. Memory drops from the decoded map to the index:
16 bytes per slot, at most half full (8 MiB for the compiler).

"Zero per-GC overhead" in this plan means exactly that: **no cost per frame or per location beyond the
eager version's**. The index build is a one-time cost paid by the first walk. Checking that the index
exists costs one out-of-line call to `lookup()` and one acquire load of an atomic flag **per walk**, not
per frame. The eager version paid only an inline `hasRecords()` there, so the difference is a few
nanoseconds per GC.

`std::call_once` alone would not give that fast path on the `build` preset. libstdc++'s `call_once`
writes two thread-locals and calls `pthread_once` out of line even when the flag is already set
(`/usr/include/c++/12/mutex`, `once_flag::_Prepare_execution`). So `lookup()` tests an
`std::atomic<bool>` first and enters `call_once` only while that flag is false (step 3).

## Background the implementer needs

- **The stack map component:**
  - `runtime/src/allocator/StackMap.hpp` / `StackMap.cpp` (138 + 316 lines on `main`).
  - `findStackMapSection` (`runtime/src/platform/StackMapSection.hpp`) returns the section's bytes in the
    loaded image on ELF, Mach-O and PE alike, so borrowing them is valid for as long as the module stays
    loaded.
- **The only production reader** is `ThreadLocalHeap::collectStackRootsFromStackMap`
  (`runtime/src/allocator/ThreadLocalHeap.cpp`, about line 1468). It runs on the mutator thread at
  every minor and major GC: it calls `hasRecords()` once, then `findRecord(ip)` for each frame, then
  iterates `rec->locations` keeping only `Indirect` ones. No other code reads `StackMapRecord`,
  `StackMapLocation`, `findRecord`, `numRecords` or `numFunctions` (checked with grep over the whole tree,
  2026-12-11).
- **The four parse sites:**

  | Site | Bytes | Call after this plan |
  |---|---|---|
  | `runtime/src/codegen/eco_entry.cpp` `initStackMapFromSelf` (native executables) | the image | `parseInPlace` |
  | `runtime/src/embed/eco_embed.cpp` `initStackMapForModuleContaining` (`.so` / `.node`) | the image | `parseInPlace` |
  | `runtime/src/codegen/EcoRunner.cpp:278` (JIT) | a buffer the engine owns | `parse` (copies) |
  | `runtime/src/codegen/ecoc.cpp:456` | a local buffer | `parse` (copies) |

- **One mutator per process** (HEAP_007), except in harnesses that call `allowMultipleMutators(true)`:
  - `test/allocator/ConcurrentTenureTest.cpp`;
  - `ConcurrencyRegisterTest.cpp`;
  - `test/gc-heap-tsan/` (`cr012_two_heap.cpp`, `fork_harness.cpp`).

  The PR's `ensureIndexed()` writes `indexed_` and the index fields on the first query, empty map or
  not, so two mutators collecting for the first time at once race on those fields. The map is not
  always empty in those binaries: the unit binary `build/test/test` runs JIT RUN lines in-process
  (`test/codegen/CodegenIsolatedTest.hpp` → `EcoRunner.cpp:278` `parse`), so `globalStackMap()` can
  hold a real section when the multi-mutator tests run. The `gc-heap-tsan` binary globs
  `runtime/src/allocator/*.cpp`, so it compiles `StackMap.cpp`.
- **Fork** (HEAP_007's fork contract, `design_docs/invariants.csv`): fork from any thread is supported,
  and the forker's heaps stay live in the child. `test/gc-heap-tsan/fork_harness.cpp` forks with two
  live heaps. A child forked while another thread was inside the one-time index build must not see a
  half-built index (step 3).
- **The TLA+ canary** (`test/tla/README.md`, section "The canary (`tla-canary`)"):
  - Every file in `runtime/src/allocator/` with a line matching the concurrency regex needs a
    `census` pin in `test/tla/manifest.txt`. The regex is in `test/scripts/check-tla-manifest.sh`,
    variable `CONC_RE`; it matches `mutex`, `std::atomic`, `memory_order`, `std::thread` and others.
  - `#include <mutex>` matches it, and so does `std::atomic`. `std::call_once` and `std::once_flag` do
    not, but `std::call_once` lives in `<mutex>`.
  - So step 3 adds a census pin for `StackMap.cpp` by the README's procedure for a new pin
    ("Adding a pin").
  - In this build the `tla-canary` target runs in **warn mode** (`ECO_TLA_CANARY_STRICT` is OFF): a
    failure prints a banner and the build still succeeds. Always check with the script itself, which
    is strict and sets its exit code: `sh test/scripts/check-tla-manifest.sh .`
  - `collectStackRootsFromStackMap` is in no `TLA-REGION`, and its edits add no concurrency line, so
    `ThreadLocalHeap.cpp`'s pins do not move.
- **Invariants:** read `design_docs/invariants.csv` before starting.
  - HEAP_020 and FORBID_HEAP_003 (stack-map roots live in `StackMapRoots`) are untouched.
  - Steps 3 and 4 add HEAP_098 for the new contract.
- **Repository rules that apply:**
  - Run tests once, output to a file.
  - Temporary files only under the session scratchpad (written `$S` below).
  - The full gate and the `ECO_HEAP_VALIDATE` suite run only on the user's explicit go.
  - Timed runs one at a time, with load < 1.0. Measure each state once against the recorded
    baseline; no alternating A/B reruns.
  - Commit messages follow `GITSTYLE.md`, with no AI attribution trailers.
  - git runs on the host, not in the container.

## The target design (what step 4 ends with)

Steps 2–4 each land part of this. It is given whole here so that no step needs a leap.

### `StackMap.hpp`

```cpp
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>
// No <mutex> here: the once flag lives in StackMap.cpp (StackMap::Lazy), so StackMap.cpp is the
// only file the TLA canary's census sees a new concurrency line in.

namespace Elm {

struct StackMapLocation { /* unchanged: Kind enum, kind, dwarfRegNum, offset, sizeInBytes */ };

// One record of a section, read in place. Valid until the next parse of the map it came from, or
// the map's destruction. A default-constructed ref is null.
class StackMapRecordRef {
public:
    StackMapRecordRef() = default;
    explicit operator bool() const { return rec_ != nullptr; }

    uint64_t patchPointID() const { return load<uint64_t>(rec_, 0); }
    uint32_t instructionOffset() const { return load<uint32_t>(rec_, 8); }
    uint16_t numLocations() const { return load<uint16_t>(rec_, 14); }

    // Decodes location `i` (< numLocations()) from its 12 bytes, as the eager parser did:
    // kind = low byte of the u16 at +0, sizeInBytes = u16 at +2, dwarfRegNum = low 16 bits of the
    // u32 at +4, offset = i32 at +8.
    StackMapLocation location(uint16_t i) const { return locationAt(rec_, i); }

    // `for (StackMapLocation loc : rec.locations())` iterates the locations by value. The range and
    // the iterator hold the record's byte pointer by value, never a pointer to the ref, so
    // `for (auto loc : m.findRecord(ra).locations())` is safe even though the ref is a temporary
    // that C++20 destroys before the loop body runs. (They cannot hold a StackMapRecordRef member:
    // the ref is an incomplete type inside its own definition.) It is a range for range-for only;
    // to fill a vector, push_back in a loop (there are no iterator traits).
    class LocationIterator {
    public:
        StackMapLocation operator*() const { return locationAt(rec_, i_); }
        LocationIterator& operator++() { ++i_; return *this; }
        bool operator!=(const LocationIterator& o) const { return i_ != o.i_; }
    private:
        friend class StackMapRecordRef;
        LocationIterator(const uint8_t* rec, uint16_t i) : rec_(rec), i_(i) {}
        const uint8_t* rec_;
        uint16_t i_;
    };
    struct Locations {
        const uint8_t* rec;
        LocationIterator begin() const { return LocationIterator(rec, 0); }
        LocationIterator end() const { return LocationIterator(rec, load<uint16_t>(rec, 14)); }
    };
    Locations locations() const { return Locations{rec_}; }

private:
    friend class StackMapLookup;
    friend class StackMap;   // buildIndex's ECO_GC_DEBUG dump constructs refs (step 4)
    explicit StackMapRecordRef(const uint8_t* rec) : rec_(rec) {}
    template <class T> static T load(const uint8_t* p, size_t off) {
        T v;
        std::memcpy(&v, p + off, sizeof v);
        return v;
    }
    static StackMapLocation locationAt(const uint8_t* rec, uint16_t i) {
        const size_t at = 16 + static_cast<size_t>(i) * 12;
        StackMapLocation loc;
        loc.kind = static_cast<StackMapLocation::Kind>(load<uint16_t>(rec, at) & 0xFF);
        loc.sizeInBytes = load<uint16_t>(rec, at + 2);
        loc.dwarfRegNum = static_cast<uint16_t>(load<uint32_t>(rec, at + 4));
        loc.offset = load<int32_t>(rec, at + 8);
        return loc;
    }
    const uint8_t* rec_ = nullptr;  // The record's first byte (its patchPointID) in the section.
};

// The index `StackMap` builds on first use: return address -> byte offset of the record.
struct StackMapIndex {
    struct Slot {
        uint64_t returnAddr = 0;
        uint64_t offset = kEmpty;   // kEmpty marks an unused slot.
    };
    static constexpr uint64_t kEmpty = ~static_cast<uint64_t>(0);

    std::vector<Slot> slots;                 // Power-of-two size, at most half full; empty if no records.
    uint64_t lo = ~static_cast<uint64_t>(0); // [lo, hi): span of the indexed return addresses.
    uint64_t hi = 0;
    size_t records = 0;                      // Distinct return addresses indexed.
    size_t functions = 0;                    // Function entries read, over all blobs.
};

// What a stack walk queries: a built index and the section bytes. Obtained once per walk from
// `StackMap::lookup()`; valid until the next parse of that map or its destruction. Querying it does
// no synchronization and writes nothing.
class StackMapLookup {
public:
    bool empty() const { return index_ == nullptr || index_->records == 0; }
    // The record whose return address is `returnAddress`, or a null ref.
    StackMapRecordRef find(uint64_t returnAddress) const;
private:
    friend class StackMap;
    const StackMapIndex* index_ = nullptr;
    const uint8_t* data_ = nullptr;
};

class StackMap {
public:
    StackMap();
    ~StackMap();
    StackMap(const StackMap&) = delete;
    StackMap& operator=(const StackMap&) = delete;

    bool parse(const uint8_t* data, size_t size, uint64_t loadBase = 0);        // copies `data`
    bool parseInPlace(const uint8_t* data, size_t size, uint64_t loadBase = 0); // borrows `data`

    // Builds the index if no call has yet (once per parse, thread-safe), then returns the lookup.
    StackMapLookup lookup() const;

    // Conveniences over `lookup()`, for tests and debugging. A stack walk calls `lookup()` once and
    // queries the result, so that it checks the index once per walk, not once per frame.
    StackMapRecordRef findRecord(uint64_t returnAddress) const { return lookup().find(returnAddress); }
    bool hasRecords() const { return !lookup().empty(); }
    size_t numRecords() const;
    size_t numFunctions() const;

private:
    struct Lazy;                        // StackMap.cpp: { atomic<bool> ready; once_flag once; StackMapIndex index; }
    void buildIndex(StackMapIndex& out) const;
    void reset(uint64_t loadBase);      // Clears everything; shared by both parse functions.

    std::vector<uint8_t> owned_;        // The copy `parse` made; empty after `parseInPlace`.
    const uint8_t* data_ = nullptr;     // The section: `owned_.data()` or the borrowed bytes.
    size_t size_ = 0;
    uint64_t load_base_ = 0;
    std::unique_ptr<Lazy> lazy_;        // Null until a parse succeeds; replaced by every parse.
};

StackMap& globalStackMap();

} // namespace Elm
```

`StackMapRecord` and its `std::vector<StackMapLocation>` are deleted in step 4. `StackMapFunction`
becomes a private detail of `buildIndex` (a local struct in `StackMap.cpp`).

### `StackMap.cpp`, the parts that are not obvious

```cpp
#include <atomic>  // census line (std::atomic, memory_order below); see step 3
#include <mutex>   // std::call_once, std::once_flag; census line

struct StackMap::Lazy {
    std::atomic<bool> ready{false};   // Set, with release, only after `index` is complete.
    std::once_flag once;
    StackMapIndex index;
};

StackMap::StackMap() = default;
StackMap::~StackMap() = default;   // Lazy is complete here.

void StackMap::reset(uint64_t loadBase) {
    owned_.clear();
    owned_.shrink_to_fit();
    data_ = nullptr;
    size_ = 0;
    load_base_ = loadBase;
    lazy_.reset();
}

bool StackMap::parse(const uint8_t* data, size_t size, uint64_t loadBase) {
    reset(loadBase);
    if (!data || size < 16 || data[0] != 3)
        return false;
    owned_.assign(data, data + size);
    data_ = owned_.data();
    size_ = size;
    lazy_ = std::make_unique<Lazy>();
    return true;
}

bool StackMap::parseInPlace(const uint8_t* data, size_t size, uint64_t loadBase) {
    reset(loadBase);
    if (!data || size < 16 || data[0] != 3)
        return false;
    data_ = data;
    size_ = size;
    lazy_ = std::make_unique<Lazy>();
    return true;
}

StackMapLookup StackMap::lookup() const {
    StackMapLookup l;
    if (!lazy_)
        return l;
    Lazy& lz = *lazy_;
    // Fast path: one acquire load. The release store below makes the finished index visible to
    // every thread that sees `ready` true.
    if (!lz.ready.load(std::memory_order_acquire)) {
        std::call_once(lz.once, [this, &lz] {
            buildIndex(lz.index);
            lz.ready.store(true, std::memory_order_release);
        });
    }
    l.index_ = &lz.index;
    l.data_ = data_;
    return l;
}
```

`buildIndex` begins with `out = StackMapIndex{};`. On glibc, `pthread_once` restarts an
initialization that a fork interrupted in another thread, and `call_once` also re-runs after an
exception (`std::bad_alloc` from the table). Either way the retry must start from an empty index, not
a half-built one. On musl or libc++ a child forked in the middle of the build would block in
`call_once` instead; HEAP_098 records that limitation (step 3).

`parse` and `parseInPlace` return true exactly when the eager `parse` did. The eager loop's first
iteration reads a blob precisely when `size >= 16 && data[0] == 3`.

`buildIndex` is the PR's `ensureIndexed` loop with four changes:

- **64-bit offsets.** `Slot::offset` is 64-bit; the slot is 16 bytes either way because of
  alignment. That deletes the PR's `recordOffset < kEmptyOffset` test. That test silently dropped
  every record past 4 GiB, and a dropped record means missed roots.
- **It writes into the `StackMapIndex&` it is given,** not into members.
- **It sizes the table before each blob's records:** `reserveFor(ix, ix.records + numRecords)`. The
  PR pre-sized only on the first blob; the compiler's section has 96 blobs. Reinsertion copies slots
  directly, not through `insert()`, which would count each record a second time:

  ```cpp
  // Grows `ix.slots` so that `n` records fit at most half full.
  void reserveFor(StackMapIndex& ix, size_t n) {
      if (n * 2 <= ix.slots.size())
          return;
      size_t cap = 1024;
      while (cap < n * 2)
          cap *= 2;
      std::vector<StackMapIndex::Slot> grown(cap);   // every slot starts empty (offset = kEmpty)
      const size_t mask = cap - 1;
      for (const auto& s : ix.slots) {
          if (s.offset == StackMapIndex::kEmpty)
              continue;
          size_t pos = static_cast<size_t>(hashAddr(s.returnAddr)) & mask;
          while (grown[pos].offset != StackMapIndex::kEmpty)
              pos = (pos + 1) & mask;
          grown[pos] = s;
      }
      ix.slots.swap(grown);
  }
  ```

  `records`, `lo` and `hi` do not change when the table grows. `n` is an upper bound: duplicates and
  dropped records only leave the table emptier.
- **It skips over the function entries' `stackSize`** with `reader.skip(8)`, and keeps `address`
  (+ `load_base_`) and `recordCount` in a local vector.

Insert:

```cpp
void insert(StackMapIndex& ix, uint64_t ra, uint64_t off) {
    const size_t mask = ix.slots.size() - 1;
    size_t pos = static_cast<size_t>(hashAddr(ra)) & mask;
    while (ix.slots[pos].offset != StackMapIndex::kEmpty) {
        if (ix.slots[pos].returnAddr == ra) {
            ix.slots[pos].offset = off;   // The later record wins, as in the eager parser.
            return;
        }
        pos = (pos + 1) & mask;
    }
    ix.slots[pos] = {ra, off};
    ++ix.records;
    if (ra < ix.lo) ix.lo = ra;
    if (ra >= ix.hi) ix.hi = ra + 1;
}
```

`StackMapLookup::find`:

```cpp
StackMapRecordRef StackMapLookup::find(uint64_t ra) const {
    if (!index_ || ra < index_->lo || ra >= index_->hi)
        return {};                       // Also covers records == 0 (lo > hi) and empty `slots`.
    const auto& slots = index_->slots;
    const size_t mask = slots.size() - 1;
    size_t pos = static_cast<size_t>(hashAddr(ra)) & mask;
    while (slots[pos].offset != StackMapIndex::kEmpty) {
        if (slots[pos].returnAddr == ra)
            return StackMapRecordRef(data_ + slots[pos].offset);
        pos = (pos + 1) & mask;
    }
    return {};
}
```

`hashAddr` is the PR's SplitMix64 finalizer, unchanged. Probing terminates because the table is at
most half full.

### The stack walk (`ThreadLocalHeap::collectStackRootsFromStackMap`)

```cpp
    const StackMapLookup sm = globalStackMap().lookup();   // the once-per-walk index check
    if (sm.empty()) {
        /* ECO_GC_DEBUG warning block unchanged */
        return counts;
    }
    ...
        const StackMapRecordRef rec = sm.find(ip + kIpToReturnAddressBias);
        if (!rec) {
            continue;
        }
        ++counts.frames_matched;

        for (const StackMapLocation loc : rec.locations()) {
            /* body unchanged */
        }
```

`location()` and the iterator are inline in the header, so the compiler sees that the walk reads only
`kind`, `dwarfRegNum` and `offset`, and drops the `sizeInBytes` load.

## Step 1: pull and rebase the PR

The PR has one commit and touches four runtime files. Its diff applies cleanly to the 2026-12-11 tree;
the only difference is one hunk offset by one line in `eco_embed.cpp` (`patch -p1 --dry-run`).

1. **Commit the work in progress first.** The tree carries uncommitted runtime and backend changes
   (several pending `commit.txt` items). Commit them on `main` on the host before anything else. Do
   not stash them: a stash would build the PR arm without them, and the base and PR arms must differ
   only by the PR.
2. **Write the benchmark** `benchmarks/stackmap-bench.cpp` (M2 below) now, with arms 0 and 1; arms 2
   and 4 are added in steps 2 and 4. It is committed with step 2.
3. **Record the baseline (before the PR):**
   1. Copy `runtime/src/allocator/StackMap.hpp` and `StackMap.cpp` to `$S/stackmap-base/`. The
      benchmark's eager arm compiles against them.
   2. Copy `build/compiler/build-kernel/bin/eco-compiler-boot.mlir` to `$S/compiler.mlir`. Every arm
      lowers this copy: a bootstrap run in between would regenerate the original, and the arms must
      lower identical input.
   3. Run the measurements of the "Measurements" section below with the `main` runtime:
      - M1 `eco --version`;
      - M2 microbenchmark, arm 0;
      - M3 self-compile.
   4. Record the numbers in the "Runs" section at the end of this file.
   5. Keep the binary as `$S/eco-base`.
4. **On the host** (the GitHub remote is named `publish` in the host worktrees):
   ```bash
   git fetch publish pull/41/head:pr-41
   git switch pr-41                 # head 02aaa2adfa
   git rebase main                  # expected: no conflicts
   ```
   Keep the author's commit as it is (authorship and message). This plan's steps 2–4 are new commits on
   top of it.
5. Build and test the rebased PR unchanged:
   - `cmake --build build --target test`, then `build/test/test 2>&1 | tee $S/step1-unit.txt`.
   - Run M1, M2 (arm 1) and M3. M2's `--verify` must pass: the PR is meant to be behaviour-preserving.
6. If anything fails here, stop and report it: the PR as submitted is broken, and later steps would
   hide that.

## Step 2: fix the placement and consistency problems

One commit. The behaviour stays the PR's (lazy, decodes into a scratch record); this step only moves
code and makes the documentation true.

1. **Check the index once per walk, not once per frame.**
   - Introduce `StackMapIndex`, `StackMapLookup` and `StackMap::lookup()` as in the target design, with
     one temporary difference: `Lazy` holds `bool built = false;` instead of a `std::once_flag`, and
     `lookup()` does `if (!lz.built) { buildIndex(lz.index); lz.built = true; }`. Step 3 swaps that for
     `std::call_once`; doing it in two steps keeps the canary work in a commit of its own.
   - In this step `StackMapLookup::find` returns `const StackMapRecord*`: it decodes into the PR's
     `thread_local StackMapRecord scratch` with the PR's `decodeRecordAt`. `StackMap::findRecord` stays
     as a one-line wrapper over `lookup().find(...)`.
   - Delete the PR's `ensureIndexed`, `indexed_`, `num_records_`, `num_functions_`, `index_`,
     `addr_lo_` and `addr_hi_`; they become the `StackMapIndex` fields.
   - Change the stack walk as in the target design, but with `const StackMapRecord* rec` and
     `rec->locations` (unchanged loop).
2. **Use 64-bit record offsets** (target design `Slot`). Delete the PR's `recordOffset < kEmptyOffset`
   condition: with it, a record past 4 GiB was dropped without a word, losing that call site's roots.
3. **Size the table per blob** (`reserveFor`, target design), not only on the first blob.
4. **Factor the shared reset** into `StackMap::reset` (the PR repeats it in both parse functions), and
   add the out-of-line constructor and destructor that `std::unique_ptr<Lazy>` needs.
5. **Make the documentation true.**
   - `StackMap.hpp` file header: "`StackMap::parse` reads them all into one table" becomes a paragraph
     covering:
     - `parse` (copy) and `parseInPlace` (borrow) only record where the section is;
     - the first `lookup()` indexes every blob;
     - records are read where they lie.

     The range-check paragraph stays, but in terms of `StackMapLookup::find`.
   - `parse` doc comment, rewritten. It returns whether the section starts with a v3 blob header (the
     same condition as before). It copies the bytes and reads nothing else. The blob-walking rules
     (alignment, stop conditions, dropped records, later duplicate wins, `assert`-only bounds) move to
     `lookup()`'s comment, since that is where they now happen. The failure case resets the map.
   - `parseInPlace` doc comment: the borrowed bytes must stay valid and unchanged until the next parse
     or the map's destruction; it is meant for sections in a loaded image.
   - Class comment: "It is empty until `parse` fills it. It has no lock: `parse` must not run while any
     other thread is using the same map." The second sentence stays. Add: "`lookup()` may be called
     from several threads at once" (true from step 3 on; in step 2 write "from one thread at a time",
     and step 3 changes it).
   - `eco_entry.cpp` `initStackMapFromSelf` comment: the section is borrowed in place and indexed on
     the first stack walk. A missing section is still not reported outside `ECO_GC_DEBUG`. The
     `ECO_GC_DEBUG` print calls `hasRecords()`, which now builds the index at startup in debug builds
     only; say so in a comment there.
   - `eco_embed.cpp` `initStackMapForModuleContaining` comment: the section is borrowed, so the module
     must stay loaded for as long as the program runs. `eco_main` lives in that module, and a host
     that unloaded it while the eco thread runs would already crash. Node never unloads addons.
   - `design_docs/lld-in-eco.md` lines 230 and 379: name `StackMap::parseInPlace` instead of
     `StackMap::parse`. Leave the rest of that paragraph's historical text (lines 377–380).
   - `design_docs/backend-parallel-optimization.md` lines 202 and 231 say `StackMap::parse` reads all
     blobs: change them to "the stack map index (`StackMap::lookup`) reads all blobs", and drop the
     stale `StackMap.cpp:120-290` line range.
   - `design_docs/theory/runtime/runtime.md` line 118 needs no change (it lists files).
6. **Unit tests**: new `test/allocator/StackMapTest.hpp` / `.cpp`.
   - Add `allocator/StackMapTest.cpp` to the `add_executable(test ...)` source list in
     `test/CMakeLists.txt`, next to `allocator/StackUnwindTest.cpp`.
   - Add `#include "allocator/StackMapTest.hpp"`, plus a suite in `test/main.cpp` following the
     `StackUnwind` pattern:
     ```cpp
     Testing::TestSuite stackMapTests("StackMap");
     registerStackMapTests(stackMapTests);
     ...
     suite.add(std::move(stackMapTests));
     ```
   - Use `Testing::UnitTest` for the fixed cases, `Testing::TestCase` with `Testing::rcCheck` for the
     property, and `TEST_ASSERT` (`test/allocator/TestHelpers.hpp`).
   - The test file has a `SectionBuilder` that writes v3 bytes into a `std::vector<uint64_t>` (for
     8-byte alignment). It supports: blobs with function entries (address, stackSize, recordCount),
     constants, records (patchPointID, instructionOffset, locations, live-outs), the 8-byte padding
     after locations and after live-outs, padding between blobs, and trailing zero padding.
   - Write every assertion through one helper, so that step 4 changes only the helper. Fill the
     vector with a `push_back` loop (step 4's location range has no iterator traits):
     ```cpp
     // The locations of the record at `ra`, or nullopt if there is none.
     std::optional<std::vector<StackMapLocation>> locationsAt(const StackMap& m, uint64_t ra);
     ```
   - The cases:
     1. Never parsed: `hasRecords()` false, `numRecords()` 0, `locationsAt` nullopt.
     2. `parse` of 0, 15 and 16 bytes with version 2 returns false and leaves the map empty. So does a
        failed parse after a successful one.
     3. One blob, two functions: records with 0, 1 and 40 locations, some with live-outs.
        - Each record is found at `function address + instructionOffset`, with every location field
          equal to what was written.
        - `ra - 1`, `ra + 1`, `lo - 1` and `hi` are not found.
        - `numRecords`, `numFunctions` and `hasRecords` match.
     4. Three blobs with padding between them and 24 bytes of trailing zeros: all records found;
        `numFunctions` sums the blobs.
     5. A function entry with `recordCount` 0 between two others: records go to the right functions.
     6. More records than the function entries account for: the extra ones are not indexed.
     7. Two records with the same return address: the later one is found; `numRecords` counts it once.
     8. Growth: 3 blobs × 1,500 records. Per-blob sizing makes the table 4,096, then 8,192, then
        16,384 slots, so the rehash path runs twice; all records found, `numRecords` = 4,500.
     9. `parse` copies. Parse from a vector, overwrite the vector with `0xFF` and free it: lookups still
        return the original locations.
     10. `parseInPlace` borrows: the returned record lies inside the given buffer. Check this in step 4
         through `StackMapRecordRef`'s address. In step 2, check that a lookup after a byte of a
         location in the buffer was changed returns the changed value (`thread_local` decode).
     11. Re-parse: parse section A, then section B; none of A's addresses are found, all of B's are.
     12. Property (`rcCheck`): random sections (1–4 blobs, 0–50 functions each, 0–200 records, 0–20
         locations, 0–3 live-outs, random constants).
         - Every record the generator kept is found with equal locations.
         - Random absent addresses are not found.
         - The generator models "later wins" and "extra records dropped" itself.
7. **Build and check.** Run these, each once, each with output to a file under `$S`:
   - `cmake --build build --target test`;
   - `build/test/test --filter StackMap`;
   - M2 `--verify` with arm 2 (`-DBENCH_API=2`, built against the step 2 tree; see M2);
   - `sh test/scripts/check-tla-manifest.sh . 2>&1 | tee $S/step2-canary.txt`: exit code 0. Nothing in
     this step adds a concurrency line.
8. **Before starting step 3**, copy `runtime/src/allocator/StackMap.hpp` and `StackMap.cpp` to
   `$S/stackmap-step2/`. git runs only on the host, so this copy is what step 3's TSan check uses to
   show that the race was real.

The step 2 commit is knowingly racy in one place: the plain `bool` is written on the first query. That
matters only in binaries that opt into several mutators and also hold a parsed map, which is the unit
binary (JIT RUN lines parse in-process). The PR as submitted has the same race, and step 3 removes it.
If every commit should be race-free on its own, land steps 2 and 3 as one commit.

## Step 3: make the lazy index thread-safe

One commit.

1. **Swap the flag.** In `StackMap.cpp`, replace `Lazy::built` with `std::atomic<bool> ready` plus
   `std::once_flag once`, and write `lookup()` and the start of `buildIndex` exactly as in the target
   design. Add `#include <atomic>` and `#include <mutex>` to `StackMap.cpp` only; the header gets
   neither (it only forward-declares `Lazy`).
   - **Why `call_once`:** it runs the build exactly once, even when several threads arrive together;
     the losers block until it finishes.
   - **Why the extra atomic:** libstdc++'s `call_once` is not a single load on its fast path (see
     "The end state"). The acquire load of `ready`, paired with the release store after the build,
     gives every thread that sees `true` a happens-before edge from the complete index, and costs one
     load per walk on every standard library.
   - **Why both live behind `unique_ptr<Lazy>`:** a `std::once_flag` cannot be reset, and each parse
     must start a new one.
   - **What stays unsynchronized:** reading `lazy_` itself. `parse` already must not run concurrently
     with readers (class comment).
   - **Update the class comment:** "`lookup()`, `findRecord()`, `hasRecords()`, `numRecords()` and
     `numFunctions()` may be called from several threads at once."
2. **Fork.** HEAP_007 supports fork from any thread, and `fork_harness.cpp` forks with two live heaps.
   Today no fork harness parses a map, so `lazy_` is null and `call_once` is never entered, but the
   design must not rely on that:
   - On glibc, a child forked while another thread was inside the build re-runs the build in its own
     `call_once`. `buildIndex` begins with `out = StackMapIndex{};`, so the re-run starts from empty.
     `ready` is still false in the child, because it is stored only after a complete build.
   - On musl and libc++, such a child would block in `call_once` forever. This needs several mutators
     (test-only) plus a fork during the first stack walk of a parsed map. Do not fix it here; record it
     in HEAP_098 and in `lookup()`'s comment.
3. **The TLA+ canary.** `#include <atomic>`, `#include <mutex>`, the `std::atomic<bool>` and the two
   `memory_order` uses are concurrency lines in an allocator file. Without a census pin for
   `StackMap.cpp`, the check fails. Follow `test/tla/README.md`: "Adding a pin", then the audit.
   1. **Choose the model.** The precedent is `runtime/src/allocator/TypeGraph.cpp`: one-time, static
      program data behind an atomic, read across threads. It was pinned to **M1**
      (`test/tla/M1-snapshot-mark/AUDIT.md`, entry of 2026-12-07; `MAPPING.md` "Canary pins (A9)").
      The stack map is the same kind of data, and the stack walk feeds the roots M1's mark starts
      from. Read M1's `MAPPING.md` to confirm that no action or variable corresponds to the stack map
      index.
      - If one does, update that model instead and run `tla-check`.
      - If M1 looks like the wrong owner (M6, thread and fork lifecycle, is the other candidate),
        stop and ask the user. Do not invent a model.
   2. **Add the pin** with `-` as its hash, in the `census` block of `test/tla/manifest.txt`:
      `census - runtime/src/allocator/StackMap.cpp - M1`
   3. **Fill in the hash.** Run `sh test/scripts/check-tla-manifest.sh . --update`. For a `-` hash it
      fills in the hash without asking for an audit, and it writes
      `test/tla/census/runtime__src__allocator__StackMap.cpp.txt`. That file is committed with the
      step.
   4. **Write the audit.** Take the first 12 hex digits of the new hash from `manifest.txt` and add
      an entry to `test/tla/M1-snapshot-mark/AUDIT.md`, modelled on the `TypeGraph.cpp` entry.
      Heading: date, "the stack map index is built once, lazily", new census pin `StackMap.cpp`
      `<prefix>`. Content:
      - **Change:** `StackMap::Lazy` holds a `std::once_flag` and an atomic `ready` flag that guard a
        one-time build of the stack map index. Once built, the index is immutable until the next
        parse, and a parse must not race with readers.
      - The index is not collector state: no collector writes it, no heap object is involved.
      - No modelled atomic step, lock, shared location or memory order is added, removed or
        reordered.
      - **Verdict: no model change needed.**
   5. **Add the row** `| census | \`runtime/src/allocator/StackMap.cpp\` | \`-\` |` to M1's
      `MAPPING.md` "Canary pins (A9)" table, next to the `TypeGraph.cpp` row.
   6. **Check.** Run `sh test/scripts/check-tla-manifest.sh . 2>&1 | tee $S/step3-canary.txt`; the
      exit code must be 0. Do not rely on the `tla-canary` build target: in this build it is in warn
      mode, and a failure only prints a banner.
4. **Invariant.** Add `HEAP_098` to `design_docs/invariants.csv` as one line (format
   `id;phase;category;status;description;source`). The description must contain no `;`, since `;`
   separates the fields. The text:
   `HEAP_098;Runtime_Heap;StackMapIndex;tested;STACK MAP INDEX (plans/lazy-stackmap-index.md). parse
   copies the section and parseInPlace borrows it (the bytes must stay valid and unchanged until the
   next parse or the map's destruction), and neither reads more than the first header. StackMap::lookup
   builds the index once per parse (std::call_once, then an atomic ready flag with release/acquire),
   and a stack walk calls lookup() once and queries the returned StackMapLookup per frame. Lookups
   write nothing and return StackMapRecordRef views into the section, valid until the next parse.
   parse/parseInPlace must not run concurrently with any lookup. Known limit: with several mutators
   (test-only, CR-012) on musl or libc++, a fork during another thread's first index build leaves the
   child blocked in call_once.;runtime/src/allocator/StackMap.hpp`

   It mentions `StackMapRecordRef`, which arrives in step 4, so add the row in step 4. Alternatively,
   add it here without the sentence about views and add that sentence in step 4.
5. **A test.** Add case 13 to `StackMapTest.cpp`. Parse a 2,000-record synthetic section, then start 8
   `std::thread`s at a `std::latch`. Each calls `lookup()` and finds every record, comparing the
   locations. The main thread joins and asserts that every thread succeeded. The test file is in
   `test/`, which the census does not cover.
6. **The TSan check** (one-off, not committed). TSan builds use g++: the clang here has no TSan
   runtime. Run both arms with `--threads 8` against the compiler binary:
   - **The step 3 tree:** `-DBENCH_API=2` (`StackMapRecordRef` does not exist yet).
     `grep -c "WARNING: ThreadSanitizer"` must print 0.
   - **The step 2 copy** (`$S/stackmap-step2/`): the count must be above 0, which shows the check
     can see the race. Grep the log rather than trusting the exit code: the racing build may also
     crash.
7. **Build and check**, each once, output to files:
   - `build/test/test --filter StackMap`;
   - `sh test/scripts/check-tla-manifest.sh .` (exit code 0);
   - M2 `--verify` (arm 2).

## Step 4: read records in place: no decoding

One commit.

1. **The header.** In `StackMap.hpp`, add `StackMapRecordRef` (with `location`, `LocationIterator` and
   `Locations`) exactly as in the target design. Change `StackMapLookup::find` and
   `StackMap::findRecord` to return `StackMapRecordRef`. Delete `struct StackMapRecord`.
2. **The .cpp.** In `StackMap.cpp`, delete `decodeRecordAt` and the `thread_local` scratch, and write
   `find` as in the target design. Move `StackMapFunction` into `StackMap.cpp` as a local struct of
   `buildIndex` with only `address` and `recordCount`.
3. **The stack walk**, as in the target design: `const StackMapRecordRef rec = sm.find(...)`,
   `if (!rec)`, `for (const StackMapLocation loc : rec.locations())`. The body of the loop does not
   change.
4. **Restore the `ECO_GC_DEBUG` output the PR deleted.** At the end of `buildIndex`, under
   `#if ECO_GC_DEBUG`:
   - the first 20 records in section order, with the PR-deleted format
     (`[stackmap-parse] record %u: func=0x%lx instOff=%u -> key=0x%lx numLocs=%u`, then up to 16
     `loc[...]` lines);
   - after the loop, the `[stackmap-summary]` counts by kind, walking every slot through a
     `StackMapRecordRef`.

   `buildIndex` cannot build a ref through `StackMapLookup` before the lookup exists. Give
   `StackMapRecordRef` a second friend, `class StackMap`, so `buildIndex` can construct one from
   `data_ + offset` (the target design already declares that friend). The output now appears at the
   first stack walk, not at startup; the comment says so.
5. **Invariant.** Add `HEAP_098` (step 3.4) if it was deferred, or add its sentence about views.
6. **Tests.** Update `locationsAt` in `StackMapTest.cpp` to build the vector with a `push_back` loop
   over `rec.locations()`. Make
   case 10 check that the ref's record lies inside the borrowed buffer, using a `friend` test accessor
   or the address of `patchPointID`'s bytes. Add case 14: a `StackMapRecordRef` from `parse` stays
   valid after the source vector is freed (the copy is `owned_`).
7. **Build and check**, each once, output to files under `$S`:
   - `cmake --build build --target test`;
   - `build/test/test 2>&1 | tee $S/step4-unit.txt` (the whole unit binary, not only the filter: the
     stack walk changed);
   - `sh test/scripts/check-tla-manifest.sh .` (exit code 0; step 4 changes no concurrency line, so
     the census hash must not move);
   - M2 `--verify` and `--threads 8` under TSan;
   - M1, M2 and M3, recorded in "Runs".
   - Confirm that the lowered compiler really contains the new runtime:
     `nm -C $S/eco-final | grep -c 'StackMapLookup::find'` must be ≥ 1, and the same count on
     `$S/eco-base` must be 0.
8. **The gc-heap-tsan harness** compiles `runtime/src/allocator/*.cpp` with g++. Build it once, as its
   `README.md` says, to make sure the new header compiles under g++ with `-fsanitize=thread`:
   `cmake -S test/gc-heap-tsan -B $S/build-heap-tsan -DCMAKE_CXX_COMPILER=g++ -G Ninja && cmake --build $S/build-heap-tsan`.
   A build is enough here. The full harness run belongs to the gate.

## Measurements

`$S` is the session scratchpad. Run every timed job alone, with load < 1.0 (`cat /proc/loadavg`).

**Producing a compiler binary that links the runtime under test.** Lowering the compiler takes about
34 s and 4.4 GiB.

```bash
cmake --build build --target EcoRuntimeStatic EcoEntryStatic eco-boot-native
build/runtime/src/codegen/eco-boot-native $S/compiler.mlir -o $S/eco-<arm>   # <arm> = base | pr | final
```

`eco-boot-native` links the runtime archives from the build tree's paths baked into it
(`EcoBootConfig.cpp`, `resolveFile`), so rebuilding those three targets is enough. `$S/compiler.mlir`
is the copy made in step 1.3.

**M1: startup.** Twenty runs; report the median wall and the median max RSS.

```bash
for i in $(seq 20); do /usr/bin/time -f "%e %M" $S/eco-<arm> --version >/dev/null 2>>$S/m1-<arm>.txt; done
```

`/usr/bin/time`'s line is the last line each run appends; the GC-stats banner goes to stdout. For
orientation: on 2026-12-11 the Stage 9 `build/compiler/build-kernel/bin/eco` (316 MB) took 0.11–0.13 s
and ran 0 minor GCs. The arms are `eco-boot-native` outputs (about 136 MB) with the identical stack
map section, so only the base arm's own M1 number is the reference.

**M2: microbenchmark.** New file `benchmarks/stackmap-bench.cpp`, written in step 1 (arms 0 and 1),
extended in steps 2 and 4, committed with step 2. Usage:

```
stackmap-bench <elf> [--verify] [--threads N] [--passes K]
```

- **Reading the section.** It reads the ELF64 section headers with `std::ifstream` and `seekg` (not
  the whole 316 MB file), finds `.llvm_stackmaps`, and reads just that section into a
  `std::vector<uint64_t>`.
- **The reference decode.** Its own decoder, independent of `StackMap`, builds a
  `std::map<uint64_t, std::vector<StackMapLocation>>` with the eager parser's rules: later duplicate
  wins, extra records dropped.
- **API arms**, selected with `-DBENCH_API=`:
  - `0` (eager, against `$S/stackmap-base`): `parse`, `hasRecords`, `findRecord` → `const StackMapRecord*`;
  - `1` (the PR as submitted): `parseInPlace`, `hasRecords`, `findRecord` → `const StackMapRecord*`;
  - `2` (step 2/3 tree): `parseInPlace`, `lookup()`, `find` → `const StackMapRecord*`;
  - `4` (final): `parseInPlace`, `lookup()`, `find` → `StackMapRecordRef`.

  A small `#if` block per arm adapts parse, the first query, lookup and location iteration; everything
  else is shared.
- **What it prints:**
  - `parse_us`: the parse call;
  - `first_query_us`: the first `hasRecords()` / `lookup()`, which is the index build for the lazy arms;
  - `hit_ns`: average over `--passes` (default 20) shuffled passes (fixed seed) over every return
    address, each iterating the locations and summing `dwarfRegNum + offset` of the `Indirect` ones
    into a checksum;
  - `miss_ns`: lookups of `ra + 1` for every `ra` (inside `[lo, hi)`, not present);
  - the checksum, which must be equal across arms;
  - `ru_maxrss` after the first query.
- **`--verify`:** compares every reference record's locations with the map's, and checks that every
  `ra + 1` that is not itself a key is absent. It prints `verify OK <n> records` or the first mismatch
  and exits 1.
- **`--threads N`:** after parse, N threads wait on a `std::latch`, then each calls the first query
  and looks up every address. Each thread's checksum must equal the reference.

Build with the `build` preset's compiler and flags (clang++, `-O2 -g -UNDEBUG`, so the reader's
asserts stay on). TSan builds use g++, because the clang here has no TSan runtime:

```bash
B=benchmarks/stackmap-bench.cpp
clang++ -std=c++20 -O2 -g -UNDEBUG -DBENCH_API=0 -I$S/stackmap-base $B $S/stackmap-base/StackMap.cpp \
    -pthread -o $S/smb-0                                   # step 1: eager baseline
clang++ -std=c++20 -O2 -g -UNDEBUG -DBENCH_API=1 -Iruntime/src/allocator $B runtime/src/allocator/StackMap.cpp \
    -pthread -o $S/smb-1                                   # step 1: the PR as submitted
clang++ -std=c++20 -O2 -g -UNDEBUG -DBENCH_API=2 -Iruntime/src/allocator $B runtime/src/allocator/StackMap.cpp \
    -pthread -o $S/smb-2                                   # steps 2 and 3
clang++ -std=c++20 -O2 -g -UNDEBUG -DBENCH_API=4 -Iruntime/src/allocator $B runtime/src/allocator/StackMap.cpp \
    -pthread -o $S/smb-4                                   # step 4

# TSan: step 3 uses API 2 (on the live tree, then on $S/stackmap-step2), step 4 uses API 4.
g++ -std=c++20 -O1 -g -fsanitize=thread -DBENCH_API=<2|4> -I<dir> $B <dir>/StackMap.cpp -pthread -o $S/smb-tsan
$S/smb-tsan build/compiler/build-kernel/bin/eco --threads 8 > $S/tsan-<label>.txt 2>&1
grep -c "WARNING: ThreadSanitizer" $S/tsan-<label>.txt   # 0 on the step 3 and step 4 trees; > 0 on stackmap-step2
```

Every arm reads the same file. Its stack map section is identical to the arms' compiler binaries
(34,812,592 bytes, 231,702 records; checked 2026-12-11), and its function addresses are link-time
values, which is what `loadBase = 0` expects.

**M3: a GC-heavy end-to-end run.** The compiler compiles itself, as Stage 8a does. Cold cache; one run
per arm.

```bash
# The package artifacts in ~/.eco must be in the same state for every arm: run once untimed first,
# so they are warm (see "Runs": a cold first run did measurably more work).
rm -rf build/compiler/build-kernel/eco-stuff
( cd build/compiler/build-kernel && ulimit -c 0 && /usr/bin/time -v -o $S/m3-<arm>.time \
    $S/eco-<arm> make --optimize --kernel-package eco/compiler \
      --local-package eco/kernel=/work/eco-kernel-cpp --local-package eco/system=/work/system-kernel-cpp \
      --output=$S/m3-<arm>.mlir /work/compiler/src/Terminal/Main.elm > $S/m3-<arm>.out 2>&1 )
```

Record:
- wall and max RSS (`.time`);
- minor and major GC cycles (the banner in `.out`). Record them, but do not require them to be equal:
  minor counts vary run to run with the same binary (see "Runs");
- the output MLIR, which must be byte-identical across arms (`cmp`).

The wipe deletes the bootstrap's cache in `build-kernel`. That is only a cache, but the next
`--target bootstrap` will then rebuild Stage 8a from cold.

**What counts as success:**

| Measure | Expected |
|---|---|
| M1 wall, final vs base | lower by roughly the eager decode time (the PR claims 56 ms on an M4) |
| M1 max RSS, final vs base | lower (the decoded map is gone) |
| M2 `first_query_us`, final | the one-time cost moved to the first GC; recorded, no target |
| M2 `hit_ns` and `miss_ns`, final vs base | equal or lower: this is the "zero per-GC overhead" claim, and it must hold |
| M2 `hit_ns`, final vs PR | lower (the PR decodes per hit) |
| M2 `--verify` | OK on every arm |
| M3 output MLIR | identical to base |
| M3 GC counts | recorded only: see the note below |
| M3 wall | within noise of base (about ±1 %); a regression beyond that is investigated before going on |

## The gate (only on the user's explicit go)

The standard full gate. Wipe the caches first:

```bash
rm -rf build/test/*/eco-stuff
find ~/.eco/0.2.0 -name "*artifacts.dat" -delete
rm -rf ~/.eco/0.2.0/packages/eco/{kernel,system,experimental}
```

Then run:
- `--target full`, `elm-tests` and `--target bootstrap` (the Stage 8c fixed point);
- `check`, `run-aot-e2e`, `stress` and the gc-heap-tsan harness run;
- the `ECO_HEAP_VALIDATE` suite, also only on the user's go.

The stack walk changed, so the E2E suites (which collect constantly) are the main evidence. Unit tests
alone are not enough.

## Commits

Four commits on `pr-41` after the rebase. The first is the author's, unchanged. Each of ours follows
`GITSTYLE.md`, with no AI attribution trailers. Suggested subjects:

1. (the PR's own) "Defer and index stack map parsing instead of decoding every record at startup"
2. "Check the stack map index once per stack walk and correct its documentation"
3. "Build the lazy stack map index under std::call_once"
4. "Read stack map records in place instead of decoding them"

**What to do with the result is the user's decision.** The options are to push to the PR's branch
(if the author allows maintainer edits), to open a new PR that supersedes #41 and credits it, or to
merge locally.

## Review log

**2026-12-11, adversarial review of the first draft** (an independent reviewer read the draft against
the code and the PR). It found no blockers; its claims were checked before the fixes went in. Fixed:

1. **Dangling ref in the location range.** `Locations` and `LocationIterator` held a pointer to the
   ref, so `for (auto loc : m.findRecord(ra).locations())` read a destroyed temporary (ASan:
   stack-use-after-scope). They now hold the record's byte pointer by value. A first attempt that
   held the ref itself did not compile, because the ref is incomplete inside its own definition. The
   corrected header was compiled with clang++ and g++. The range has no iterator traits, so
   `locationsAt` uses a `push_back` loop.
2. **Wrong canary procedure.** A new pin starts with `-` as its hash, and `--update` fills it in
   without asking for an audit (`test/tla/README.md`, "Adding a pin"). The steps are now in the order
   that works:
   - add the pin with `-`, run `--update`, then write the audit quoting the new prefix;
   - add the A9 row in `MAPPING.md` and commit the generated census text;
   - check with the script, since the `tla-canary` target is in warn mode.

   The model is now M1, following the `TypeGraph.cpp` precedent, instead of M6.
3. **Wrong fork claim.** The draft called a fork during the build "already unsupported". In fact
   HEAP_007 supports fork from any thread. `buildIndex` now resets its output first, so a glibc
   re-run after a fork (or after an exception) starts clean, and the musl/libc++ limit is recorded in
   HEAP_098.
4. **Wrong fast-path claim.** The claim "`call_once` is one acquire load" is false for libstdc++. An
   atomic `ready` flag now gives one acquire load on every library. The plan states the per-walk cost
   honestly: one out-of-line call and one load per GC.
5. **Bench and TSan commands.**
   - The step 3 TSan run needs API 2.
   - The step 2 sources must be copied before step 3, since there is no git here.
   - The bench is written in step 1, because step 1 measures arms 0 and 1.
   - Arm names are now numbers.
   - Non-TSan arms build with clang++; TSan builds with g++.
6. **Gaps.**
   - `reserveFor` is written out.
   - Case 8's table sizes are corrected.
   - Work in progress must be committed, not stashed, before the rebase.
   - The compiler MLIR is copied once, so every arm lowers the same input.
   - The step-2 commit's remaining race in the unit binary (JIT parses in-process) is stated.
   - The doc line numbers are corrected, and `backend-parallel-optimization.md` is added.
   - HEAP_098's text has no `;`.

After these fixes, the target header plus a stand-in `.cpp` were checked in the scratchpad:
- the `.cpp` held `Lazy` with its atomic flag, `lookup()`, `reserveFor`, `insert` and `find`, plus a
  synthetic `buildIndex`;
- both compiled with clang++ and g++;
- 8 threads racing the first `lookup()` found all 5,100 records across three table growths, with 0
  ThreadSanitizer warnings;
- a range-for over a temporary ref's `locations()` compiled and ran.

## Runs

All on 2026-12-11, this container, load < 1.0, one job at a time. `base` = `main` before the PR, `pr` =
PR #41 as submitted (rebased), `final` = steps 2–4. The compiler binaries were all lowered from the same
`$S/compiler.mlir` (`eco-compiler-boot.mlir` of 13:48), so they differ only in the runtime they link.

**Correctness**

| Check | base | pr | final |
|---|---|---|---|
| M2 `--verify` on the compiler's section (231,702 records, 231,702 absent addresses) | OK | OK | OK (steps 2 and 4) |
| Unit binary `build/test/test` | — | 3,425 / 3,425 | 3,440 / 3,440 (16 StackMap tests among them) |
| `StackMap` suite after steps 2 / 3 / 4 | — | — | 14 / 15 / 16 pass |
| TSan, `stackmap-bench --threads 8` | — | — | 0 warnings (step 3 and step 4); the saved step 2 copy: 3 data races, as expected |
| `check-tla-manifest.sh .` | — | — | exit 0 after steps 2, 3 and 4 (new pin `StackMap.cpp` `25208234e641`, M1) |
| gc-heap-tsan harness | — | — | builds with g++ (not run: gate) |
| M3 output MLIR | reference | identical | identical (two runs) |

**M1: `eco --version`, 20 runs, medians** (wall measured with `EPOCHREALTIME`)

| Arm | wall (ms) | min–max (ms) | max RSS (kB) |
|---|---|---|---|
| base | 124.5 | 115.2–132.8 | 114,648 |
| pr | 11.7 | 11.1–12.6 | 34,312 |
| final | 11.4 | 10.9–13.0 | 34,100 |

**M2: `stackmap-bench` on the compiler's section** (34,812,592 B; 20 passes; one quiet session)

| Arm | parse (µs) | first query (µs) | RSS added by the map (kB) | hit (ns) | miss (ns) |
|---|---|---|---|---|---|
| 0 eager | 82,340 | 0.4 | +47,900 | 171.6 | 27.7 |
| 1 PR | 0.1 | 15,734 | +12,164 | 116.3 | 22.6 |
| 2 step 2 | 0.7 | 15,145 | +12,112 | 112.0 | 20.7 |
| 4 final | 1.1 | 15,948 | +12,144 | 80.5 | 18.8 |

A hit is one lookup plus reading every location of the record (9.6 on average); the checksum was equal
in every arm. The final arm's per-frame cost is 53 % below the eager parser's and 31 % below the PR's:
the open-addressing table and the in-place records touch fewer cache lines than `unordered_map` nodes
and heap vectors, and nothing is decoded. The one-time index build (about 16 ms) moves from startup to
the first GC.

**M3: cold self-compile (Stage 8a), warm package cache**

| Arm | wall | max RSS (kB) | minor GC | major GC | objects allocated |
|---|---|---|---|---|---|
| base | 1:03.07 | 7,330,316 | 1,788 | 8 | 280,683,495 |
| pr | 1:03.07 | 7,214,088 | 1,788 | 8 | 280,683,545 |
| final, run 1 | 1:01.82 | 7,241,368 | 1,727 | 8 | 280,683,710 |
| final, run 2 | 1:02.44 | 7,240,392 | 1,785 | 8 | — |

- **The first base run is void.** It rebuilt the `~/.eco` package artifacts (written at 15:32:40), which
  the next run reused: 286.6 M objects and 1,827 minors against 280.7 M. Base was rerun with the cache
  warm, as every later run had it. **A cold M3 must also delete the package artifacts, or warm them
  first.**
- **Minor GC counts are not deterministic in today's runtime.** The same `final` binary gave 1,727 and
  then 1,785 minors with identical allocation and output. The plan's expectation of identical counts
  came from a note of 2026-08-18 (n = 6). The region nursery's background tenure work, added since,
  overlaps the mutator, so counts now depend on timing; base and pr agreeing at 1,788 was chance.
  Major counts (8) and the output MLIR were identical in every run.
- **Wall** is flat to slightly lower (−1.0 % to −2.0 %), within the ±1.1 % noise floor plus the GC-count
  variation above.

**Gate (2026-12-11), all green:** `full` (JIT E2E 3,440/3,440, JS E2E 351/0 with 16 skipped, node-addon and
driver-cli pass), `elm-tests` 22,535/0, `bootstrap` (Stage 4b and 8c fixed points), `check` 3,440/3,440 after a
second cache wipe, `run-aot-e2e` 1,643/1,643, JS kernel overrides 33/0, `stress` 115/115, the strict canary
script, and the gc-heap-tsan default run (0 TSan warnings). The harness needed two test-only fixes first, from
the primitive-boxing work: its box permit was inside the trace-only block, and the `ylos-sweep` arm put boxed
Ints in Arrays (HEAP_046); its leaves are now `Just n` Customs.

## Implementation notes (2026-12-11)

- The tree already had the PR rebased onto `master` (done on the host); its diff reverse-applied
  cleanly, so the eager baseline sources were recreated from it in `$S/stackmap-base/`, and the base
  compiler binary was built by reverse-applying the PR, building, lowering, and re-applying it.
- `StackMapRecordRef` gained a public `bytes()` (the record's first byte), which test case 10 uses to
  check that a record borrowed with `parseInPlace` lies in the caller's buffer.
- The census line set of `StackMap.cpp` is `#include <mutex>`, the `std::atomic<bool>` and its two
  `memory_order` uses (`#include <atomic>` does not match the regex). Step 4 did not move the hash.
- Steps 2–4 are one working-tree change on top of the author's commit; `commit.txt` describes it as one
  commit. Snapshots of the touched files after steps 2, 3 and 4 are in the session scratchpad
  (`snap-step2/`, `snap-step3/`, `snap-step4/`) if separate commits are wanted for steps 3 and 4.
