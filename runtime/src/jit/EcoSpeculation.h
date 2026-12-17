//===- EcoSpeculation.h - Speculative lowering: policy, budgets, priority --===//
//
// Speculative lowering (plans/eco-run-jit-06-speculative-lowering.md): after
// the guest's `main` starts, compile threads that no first call needs lower
// units nobody has called yet, in unit plan order (policy `plan`), and keep
// each object until the unit's first call links it on compile thread 0 while
// the mutator waits (HEAP_103 JitSpeculativeLowering). This header holds the
// defaults and the platform pieces: the policy a run resolves to, how many
// threads speculate, the memory a run may still take, and the speculative
// threads' lower priority. The scheduler (EcoUnitScheduler.h) and the engine
// (EcoLazyEngine.h) do the rest.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JIT_SPECULATION_H
#define ECO_JIT_SPECULATION_H

#include "EcoJITTypes.h"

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
