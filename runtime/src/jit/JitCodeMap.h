//===- JitCodeMap.h - The JIT code map a crash handler can read -----------===//
//
// Lets a signal handler turn an address into the name of the JIT function that
// contains it, while other threads are still adding code.
//
// The map holds address ranges, each with a symbol name. Ranges are added in
// segments: a segment is the ranges of one object, that is, of one piece of
// code that the caller publishes in one call, and the caller gives it a number,
// its key. A caller that is about to free the code of an object should first
// retire its segment, so that lookups stop finding it.
//
// Code is linked while the program runs, and a crash can happen on any thread
// at any moment, so a lookup may interrupt or overlap a change to the map. It
// therefore takes no lock and allocates nothing, and whatever it reads is never
// moved or freed. The price is that memory is not reclaimed: a retired segment
// is only marked, and still counts towards the size limit of the map.
//
// This header includes no LLVM header, so that a crash reporter can use the map
// without depending on LLVM.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JIT_CODE_MAP_H
#define ECO_JIT_CODE_MAP_H

#include <cstddef>
#include <cstdint>

namespace eco::run {

/// The bit of `JitCodeRange::flags` that says the code in the range sets up no
/// stack frame of its own, as in a stub that only jumps. While the program
/// counter is in such a range, the frame is still as the call left it: on
/// x86-64 the word at the stack pointer is the return address into the caller.
inline constexpr uint32_t kJitCodeNoFrame = 1;

/// The addresses occupied by one named piece of JIT code, such as a function or
/// a stub.
struct JitCodeRange {
    uint64_t start;
    uint64_t end;       ///< Exclusive.
    const char *name;   ///< NUL-terminated. Not owned; in a published range it must never be freed.
    uint32_t flags;     ///< `kJitCodeNoFrame` or 0.
};

/// Returns the published range that contains `pc`, or null if there is none in
/// a segment that is not retired. If several segments have such a range, the
/// one published last wins.
///
/// May be called on any thread, in a signal handler too, while segments are
/// being published or retired. A segment published during the call may not be
/// seen, and one retired during the call may still be found. The returned range
/// stays readable until the process ends, even if its segment is retired and the
/// code it describes is freed. The time taken grows with the number of segments
/// ever published.
const JitCodeRange *findJitCode(uint64_t pc);

/// Makes the `count` ranges at `ranges` visible to lookups, as the segment
/// `key`. Returns false, publishing nothing, if the map is full. With a `count`
/// of 0 it publishes nothing and returns true; otherwise `ranges` must not be
/// null.
///
/// The ranges must be sorted by `start` and should not overlap: a lookup tests
/// only the last range of a segment that starts at or below the address. The
/// map keeps `ranges` itself, not a copy, so once published the array and the
/// names in it must never be changed or freed.
///
/// Lookups may run at the same time, but calls to this function must not
/// overlap one another; the caller provides the lock. It allocates memory, so
/// it must not be called in a signal handler.
bool publishCodeSegment(uint64_t key, const JitCodeRange *ranges, size_t count);

/// Hides every segment published with `key` from later lookups on this thread,
/// and from lookups on another thread that synchronisation orders after this
/// call. Does nothing if there is none. Lookups may run at the same time; a
/// segment whose publication overlaps this call may be missed.
///
/// Call it before the code of the segment is freed, so that the map does not
/// give the old names to whatever is placed at those addresses next. The ranges
/// and names must still not be freed, because a lookup may be reading the ranges
/// or may have returned one, whose name can then still be read.
void retireCodeSegment(uint64_t key);

} // namespace eco::run

#endif // ECO_JIT_CODE_MAP_H
