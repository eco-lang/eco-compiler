//===- JitCodeMap.h - The JIT code map a crash handler can read -----------===//
//
// Every JIT function, stub and lazy entry of an eco-run process, as address
// ranges with their symbol names, for the perf map and the crash report
// (plans/eco-run-jit-15-tooling-and-release.md, D2). The lazy engine links
// objects while the program runs, so the map grows during the run; a reader
// may be a signal handler on any thread at any moment, so lookups take no
// lock, allocate nothing and read only memory that is never freed or moved.
//
// No LLVM header: the crash reporter (JitCrashReport.cpp) includes only this.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JIT_CODE_MAP_H
#define ECO_JIT_CODE_MAP_H

#include <cstddef>
#include <cstdint>

namespace eco::run {

// JitCodeRange::flags: the range has no frame of its own (a stub or lazy
// entry of the lazy engine's stub block): while pc is in it, the caller's
// return address is the word at sp.
inline constexpr uint32_t kJitCodeNoFrame = 1;

/**
 * One function's code.
 */
struct JitCodeRange {
    uint64_t start;
    uint64_t end;       // exclusive
    const char *name;   // NUL-terminated; lives until the process ends
    uint32_t flags;     // kJitCodeNoFrame or 0
};

// The loaded JIT code range that contains `pc`, or null. Async-signal-safe: no
// lock, no allocation; reads only published memory that is never freed;
// segments published while it runs are not seen by that call.
const JitCodeRange *findJitCode(uint64_t pc);

// Publishes `count` ranges sorted by start (the array and the names must never
// be freed) for the object `key`, while readers may be running. Returns false
// when the table is full; a call with `count == 0` publishes nothing and
// returns true. Not async-signal-safe; one writer at a time (callers hold
// their own mutex).
bool publishCodeSegment(uint64_t key, const JitCodeRange *ranges, size_t count);

// Marks the segment of `key` dead, so no reader finds its ranges any more,
// before its code is freed (a host that destroys an engine; eco-run never
// does). The segment's own memory stays allocated.
void retireCodeSegment(uint64_t key);

} // namespace eco::run

#endif // ECO_JIT_CODE_MAP_H
