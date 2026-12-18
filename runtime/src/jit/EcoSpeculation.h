//===- EcoSpeculation.h - Speculative lowering: policy, budgets, priority --===//
//
// Speculative lowering (plans/eco-run-jit-06-speculative-lowering.md): after
// the guest's `main` starts, compile threads that no first call needs lower
// units nobody has called yet (policy `refs`: the units near those the program
// called, by any reference one step out and by direct calls further, closure
// wrappers lowered only on demand; `plan`: in unit plan order), and keep each object until the unit's
// first call links it on compile thread 0 while the mutator waits (HEAP_103
// JitSpeculativeLowering). Speculation is bounded: it reaches only so far from
// what the program called, and goes quiet when the program stops reaching new
// code. This header holds the defaults and the platform pieces: the policy a
// run resolves to, how many threads speculate, the bounds, the memory a run may
// still take, and the speculative threads' lower priority. The scheduler
// (EcoUnitScheduler.h) and the engine (EcoLazyEngine.h) do the rest.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JIT_SPECULATION_H
#define ECO_JIT_SPECULATION_H

#include "EcoJITTypes.h"

#include <chrono>
#include <cstdint>
#include <string>

namespace eco::jit {

// The policy when neither a switch nor ECO_RUN_SPECULATE gives one (U10: on
// by default; `refs`, SP-1's choice with the compiler included).
constexpr SpeculatePolicy kDefaultSpeculatePolicy = SpeculatePolicy::Refs;
// No new speculative job starts while held objects take this many bytes
// (Design 7; LazyEngineOptions::speculationHeldBytes overrides it).
constexpr uint64_t kDefaultSpeculationHeldBytes = 256ull << 20;
// How much a speculative thread's nice is raised above the process's on Linux
// (capped at 19), as the background markers' CONC_MARK_PRIORITY values 1-19
// are applied.
constexpr int kSpeculativeNice = 10;
// No new speculative job starts while the machine or the cgroup has less
// than this much memory to spare, plus `kSpeculativeJobBytes` per job.
constexpr uint64_t kSpeculationMemoryFloor = 1ull << 30;
// The memory one speculative job is assumed to take (Design 7). Set by step 9:
// the next power of two above 2 x (RSS(8) - RSS(1)) / 7 of eager Bench at -O2
// with 8 and 1 compile threads (519,624 and 411,600 KiB: 30.1 MiB).
constexpr uint64_t kSpeculativeJobBytes = 32ull << 20;

// Bounded speculation (plans/eco-run-jit-06-speculative-lowering.md, "Bounded speculation
// (2026-12-17)"): speculation follows what the program calls and goes quiet when the program
// stops reaching new code. Chosen by measurement on both sides of the trade (jit-core run time
// against AOT; the compiler's optimized self-build), llvm_assertions=OFF, 12 CPUs:
//
// Policy refs lowers ahead only units within this many reference steps of a unit that a first
// call published. Self-build wall / speculative CPU-s: unbounded 133.3 s / 333; 3 -> 142.0 / 212;
// 2 -> 146.8 / 191; 1 -> 161.2 (old unbounded refs without the quiet stop: 139.3 / 364). 3 is
// the smallest reach within 5 % of the old refs; jit-core is 1.070 x AOT at 3 and at 2. (Measured
// when every step followed every reference; 3 was kept when later steps became direct calls only
// and closure-wrapper units transparent, `kSpeculationDeepEdgeKinds` in EcoUnitPlan.h.)
constexpr uint32_t kSpeculationReach = 3;
// No new speculative job starts once this long has passed since the latest first call after
// main (a call of a unit not yet linked; until the first one speculation is armed)...
// 100 ms ends speculation about a tenth of a second after a benchmark's warm-up has reached all
// its code (Bench json: its first calls end 0.69 s after main, the timed runs follow).
constexpr std::chrono::milliseconds kSpeculationQuiet{100};
// ...or this percentage of the time from main's start to that first call, when longer: a program
// that has kept reaching new code for long keeps speculation armed across longer spells. On the
// self-build's first-call timeline it leaves speculation off for 5.8 s of 122 s instead of 57.6 s
// with 100 ms alone (measured at reach 2: 146.8 s against 149.3 s).
constexpr unsigned kSpeculationQuietPercent = 10;

// Resolves the policy of a run: `requested` unless it is Default, else
// ECO_RUN_SPECULATE when set, else kDefaultSpeculatePolicy; then Off unless
// the run is lazy and `speculativeThreadCount(threads, ...)` is above 0.
// Returns Off with `error` set ("ECO_RUN_SPECULATE: expected off, plan or
// refs, got '<v>'") when the variable holds anything else.
SpeculatePolicy resolveSpeculatePolicy(SpeculatePolicy requested, bool lazy, unsigned threads,
                                       std::string &error);

// The number of speculative threads S of a run with `threads` compile threads:
// min(max(1, (threads - 1) / 2), availableCpuCount() - 1) when lazy with a
// policy other than Off and threads >= 2, else 0. One CPU is left for the
// mutator; half of the other compile threads speculate (SP-4's fallback,
// plans/eco-run-jit-06-speculative-lowering.md step 9).
unsigned speculativeThreadCount(unsigned threads, bool lazy, SpeculatePolicy policy);

// The CPUs this process may use (Elm::gc::availableCpus: the affinity mask
// lowered to the cgroup v2 quota), at least 1.
unsigned availableCpuCount();

// The memory the process may still take, in bytes: the smaller of
// MemAvailable (/proc/meminfo) and `cgroupMemoryHeadroom` of the process's own
// cgroup v2 (/proc/self/cgroup under /sys/fs/cgroup). UINT64_MAX where it
// cannot be read (outside Linux). Reads files: callers cache it, outside any
// lock the mutator may wait for.
uint64_t availableMemoryBytes();

// The smallest memory.max - memory.current (0 when over the limit) of the
// cgroup v2 that `procSelfCgroup` (the text of /proc/self/cgroup) names, and
// of every cgroup above it up to `cgroupRoot`, the cgroup v2 mount; cgroups
// whose memory.max is "max" or missing are skipped. UINT64_MAX when no limit
// applies or the text has no cgroup v2 line ("0::<path>").
uint64_t cgroupMemoryHeadroom(const std::string &cgroupRoot, const std::string &procSelfCgroup);

// Lowers the calling thread's priority for speculative work: on Linux its nice
// becomes min(19, its nice + kSpeculativeNice), relative to the process's, which
// an unprivileged thread cannot undo (a speculative thread never takes other
// work). Does nothing elsewhere.
void setSpeculativePriority();

} // namespace eco::jit

#endif // ECO_JIT_SPECULATION_H
