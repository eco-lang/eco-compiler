//===- EcoSpeculation.h - Speculative lowering: policy, budgets, priority --===//
//
// A lazy run compiles most functions when the program first calls them, and the
// program waits meanwhile. Speculation shortens those waits by doing part of the
// work ahead of the call, on other threads. This header decides how much of the
// machine that may take.
//
// The JIT compiles in units, normally of one or more functions. Lowering a unit turns it into an object file, and
// linking makes the object callable. After the program's `main` starts, speculative threads lower units that have not
// been called yet. `SpeculatePolicy` says which ones. If a unit is lowered before its first call, it is held: its
// object is kept in memory, unlinked, until that call. Compile thread 0 then links it while the program waits. If the
// first call comes while the unit is still being lowered, the program waits for that job too.
//
// A held object that is never called is wasted work, so speculation is bounded in
// four ways:
//
// - Threads. Only some of the compile threads speculate. On Linux they also try to
//   lower their own priority.
// - Reach. `SpeculatePolicy::Refs` follows references from a unit the program has
//   called, or from another starting point, for a few steps only.
// - Time. A program that has stopped calling new code probably has what it needs.
//   Once the quiet window has passed since the latest first call, no new job
//   starts until the next one.
// - Memory. No new job starts while the held objects take too much, or while the
//   system has too little to spare.
//
// This header has the default bounds, and functions that choose a run's policy
// and thread count and, on Linux, estimate the memory that is left and lower a
// thread's priority. `EcoUnitScheduler.h` runs the jobs and applies the bounds,
// and `EcoLazyEngine.h` passes the bounds to it.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JIT_SPECULATION_H
#define ECO_JIT_SPECULATION_H

#include "EcoJITTypes.h"

#include <chrono>
#include <cstdint>
#include <string>

namespace eco::jit {

/// The policy `resolveSpeculatePolicy` starts from if neither the host nor
/// `ECO_RUN_SPECULATE` chose one. The run's policy can still end as `Off`.
constexpr SpeculatePolicy kDefaultSpeculatePolicy = SpeculatePolicy::Refs;
/// The size of the held objects, in bytes, from which no new speculative job
/// starts, unless `LazyEngineOptions::speculationHeldBytes` gives another.
///
/// Jobs already running still finish, so the held objects can grow past it.
constexpr uint64_t kDefaultSpeculationHeldBytes = 256ull << 20;
/// The amount `setSpeculativePriority` adds to a thread's nice value on Linux,
/// where a higher value means a lower priority.
constexpr int kSpeculativeNice = 10;
/// The part of the available memory, in bytes, that is set aside for the rest of
/// the system when deciding whether a speculative or tier job may start.
///
/// A new speculative job starts only if the latest reading of
/// `availableMemoryBytes` covers this, `kSpeculativeJobBytes` for each background
/// job already running, and the same again for the new one.
constexpr uint64_t kSpeculationMemoryFloor = 1ull << 30;
/// The memory, in bytes, that one speculative job is assumed to take.
///
/// It is an estimate used to decide whether a job may start. Nothing stops a job
/// from taking more.
constexpr uint64_t kSpeculativeJobBytes = 32ull << 20;

/// The largest number of reference steps between a unit that a first call made
/// callable and a unit that `SpeculatePolicy::Refs` lowers ahead because of it.
///
/// A unit that the called unit refers to is one step away. `SpeculatePolicy::Refs`
/// says which references count as steps. Start-up units and units given to
/// `UnitScheduler::seedSpeculation` are starting points too. When a held unit is
/// called, it becomes a starting point itself. The value is a compromise: a longer
/// reach saves more waiting and wastes more CPU time on units that are never
/// called.
constexpr uint32_t kSpeculationReach = 3;
/// The shortest quiet window: how long after the latest first call new speculative
/// jobs may still start.
///
/// Only first calls made after `main` started count, and only those of units not
/// yet linked. Before the first of them there is no time limit. The value is a
/// compromise: a longer window lowers more units ahead for a program that pauses
/// between first calls, and wastes more CPU time once a program has reached all
/// its code.
constexpr std::chrono::milliseconds kSpeculationQuiet{100};
/// The quiet window as a percentage of the time from the start of `main` to the
/// latest first call, used when that is longer than `kSpeculationQuiet`.
///
/// It keeps speculation going across longer pauses in a program that has gone on
/// reaching new code for a long time.
constexpr unsigned kSpeculationQuietPercent = 10;

/// Returns the speculation policy that `requested` and the environment give a
/// run with `threads` compile threads, which is never
/// `SpeculatePolicy::Default`. The engine may still turn speculation off for
/// other reasons. `lazy` says whether the run compiles functions on their first
/// call.
///
/// The choice is `requested`. If that is `Default`, it is the value of the
/// environment variable `ECO_RUN_SPECULATE`, or `kDefaultSpeculatePolicy` if the
/// variable is not set. The result is `Off` whatever was chosen if
/// `speculativeThreadCount` gives the run no threads.
///
/// If the variable is read and is not `off`, `plan` or `refs`, the function
/// returns `Off` and sets `error` to a message for the user, even for a run that
/// could not speculate. Otherwise it leaves `error` unchanged.
SpeculatePolicy resolveSpeculatePolicy(SpeculatePolicy requested, bool lazy, unsigned threads,
                                       std::string &error);

/// Returns how many of a run's `threads` compile threads speculate once `main` has
/// started.
///
/// It is half of the threads other than thread 0, rounded down but at least 1, and
/// at most one less than `availableCpuCount()`, which leaves a CPU for the program.
/// It is 0, so that nothing is speculated, if `lazy` is false, `policy` is `Off` or
/// `Default`, `threads` is below 2, or only one CPU is available.
unsigned speculativeThreadCount(unsigned threads, bool lazy, SpeculatePolicy policy);

/// Returns how many CPUs this process may use, at least 1, as
/// `Elm::gc::availableCpus` counts them.
unsigned availableCpuCount();

/// Returns an estimate, in bytes, of the memory this process may still take, or
/// `UINT64_MAX` if no limit is known.
///
/// On Linux it is the smaller of the system's available memory (`MemAvailable` in
/// `/proc/meminfo`) and the `cgroupMemoryHeadroom` of the process's own cgroup. A
/// source that cannot be read is left out, and cgroup v1 limits are not seen. On
/// other systems the result is always `UINT64_MAX`.
///
/// On Linux every call reads files. A caller that asks often should keep the
/// result for a while, and should not call this while holding a lock that the
/// running program may wait for.
uint64_t availableMemoryBytes();

/// Returns how many bytes a process may still take under the cgroup v2 memory
/// limits that apply to it, or `UINT64_MAX` if none is found.
///
/// `procSelfCgroup` is the text of the process's `/proc/self/cgroup`, whose line
/// `0::<path>` names its cgroup. `cgroupRoot` is the directory where cgroup v2 is
/// mounted. A cgroup's headroom is its `memory.max` less its `memory.current`, or 0
/// if it is over the limit. The result is the smallest headroom among the named
/// cgroup and those above it, up to and including the root. A cgroup is skipped if
/// it has no limit (`max`) or if either file cannot be read. Without a line for
/// cgroup v2 the result is `UINT64_MAX`.
uint64_t cgroupMemoryHeadroom(const std::string &cgroupRoot, const std::string &procSelfCgroup);

/// Lowers the priority of the calling thread, where the system allows it, for
/// background work.
///
/// On Linux it adds `kSpeculativeNice` to the thread's nice value, up to 19. A
/// failure is ignored and leaves the priority as it was. On other systems the
/// function does nothing.
///
/// Nothing here restores the priority, and an unprivileged thread may not be
/// allowed to raise it again. So a thread that will still take first calls from
/// the scheduler's queue must not call this. A first call may still have to
/// wait for a thread that did, if that thread is already lowering the unit.
void setSpeculativePriority();

} // namespace eco::jit

#endif // ECO_JIT_SPECULATION_H
