//===- KernelExports.h - C-linkage exports of the Eco kernel functions ----===//
//
// Elm code compiled to native code cannot call a C++ function by its C++ name. This header declares the functions
// with C linkage through which it reaches the C++ side of the `eco/kernel` package: the kernel modules Crash, MVar,
// Hash, GC and NativeDriver. It also has the guard that keeps a C++ exception from leaving such a function.
//
// An *export* is one of these functions. `Eco_Kernel_<Module>_<function>` is the kernel function that Elm code calls
// as `Eco.Kernel.<Module>.<function>`. A suffix `_Int`, `_Float` or `_Char` marks a variant of it, which the compiler
// chooses where a value whose type the kernel leaves open is known to be of that type. The two functions with
// `register` in their names are not kernel functions, but are for the C++ code that starts a program.
//
// An `HPtr` is an Elm value in the form compiled code passes it: a reference to a heap object, or an embedded
// constant such as Unit, True or the empty String. An Int is passed as an `int64_t`, except that the id of an MVar is
// declared `uint64_t`, and a Float as a `double`. A Char is a code point, which the variants below return as a
// `uint32_t` and take as a `uint64_t`.
//
// Most exports return a Task, and calling one does none of the Task's work. The work is done each time the Task runs,
// so a Task that is run twice does it twice. The comment on such an export says what the Task does and how it can
// fail. The Crash and Hash exports and the `register` functions return no Task, and act when they are called.
//
// An export that returns a Task or a String can allocate on the Elm heap, and so run a garbage collection, which can
// move or free any object its caller has not rooted. The exports are for the thread that runs Elm code.
//
// An exception must not leave a function with C linkage that compiled code calls, so the definitions of the exports
// wrap their bodies in `ECO_KERNEL_GUARD`; the two `register` functions do not.
// `test/scripts/check-eco-kernel-guard.sh` looks for an export that lacks the guard. For an export that returns a Task,
// the guard covers only the making of the Task, not the work done when it runs.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_KERNEL_EXPORTS_H
#define ECO_KERNEL_EXPORTS_H

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <new>
#include "../../../runtime/src/allocator/Heap.hpp"
#include "../../../runtime/src/platform/Fatal.hpp"
using Elm::HPtr;

namespace Eco {
namespace Kernel {

/// Reports a native fault that cannot be delivered as a Task failure, with the text `what`, and aborts the process.
///
/// This is `Elm::Platform::reportFatal`, which says what is written and what is cleaned up first, under a name in the
/// kernels' own namespace. `what` may be null.
[[noreturn]] inline void reportFatal(const char* what) {
    ::Elm::Platform::reportFatal(what);
}

} // namespace Kernel
} // namespace Eco

/// Runs the statements `BODY`, and ends the process through `Eco::Kernel::reportFatal` if a C++ exception escapes them.
///
/// It is for the body of a function with C linkage, which an exception must not leave. A `std::bad_alloc` is reported
/// as running out of memory, any other `std::exception` by its `what()`, and anything else as an unknown native
/// exception.
///
/// The macro expands to a `try` statement and its handlers, so in a function with a result `BODY` must itself return
/// one. `BODY` is a single macro argument: a comma in it that is not inside parentheses, such as one between template
/// arguments or in a braced list, splits it.
#define ECO_KERNEL_GUARD(BODY)                                                 \
    try {                                                                      \
        BODY                                                                   \
    } catch (const std::bad_alloc&) {                                          \
        ::Eco::Kernel::reportFatal("out of memory in kernel");                 \
    } catch (const std::exception& ecoGuardEx) {                               \
        ::Eco::Kernel::reportFatal(ecoGuardEx.what());                         \
    } catch (...) {                                                            \
        ::Eco::Kernel::reportFatal("unknown native exception in kernel");      \
    }

extern "C" {

//===----------------------------------------------------------------------===//
// Crash Module - unrecoverable errors
//===----------------------------------------------------------------------===//

/// Writes the String `message` to stderr, with a native backtrace where the C library can make one, and ends the
/// process with status 1, as `Eco::Kernel::Crash::crash` describes. Acts when called, and never returns.
HPtr Eco_Kernel_Crash_crash(HPtr message);

/// Does what `Eco_Kernel_Crash_crash` does, for a call whose result is an Int. The declared result only gives the call
/// the type that the code around it expects.
int64_t Eco_Kernel_Crash_crash_Int(HPtr message);
/// Does what `Eco_Kernel_Crash_crash` does, for a call whose result is a Float.
double Eco_Kernel_Crash_crash_Float(HPtr message);
/// Does what `Eco_Kernel_Crash_crash` does, for a call whose result is a Char.
uint32_t Eco_Kernel_Crash_crash_Char(HPtr message);

//===----------------------------------------------------------------------===//
// MVar Module - concurrency primitives
//===----------------------------------------------------------------------===//

// An MVar is a slot, named by an Int id, that is either empty or holds one value. A Task that has to wait for the slot
// to become full or empty *parks*: its process is set aside, the scheduler goes on with others, and a later MVar Task
// that changes the slot resumes it. `Eco::Kernel::MVar` says in which order parked processes are served.
//
// If no MVar has the given id when they run, the read, take and put Tasks fail with an IO error tuple
// `( tag, path, message )`: the Int 0, the empty String, and `MVar not found: <id>`.

/// Returns a Task that creates an empty MVar and succeeds with its id, an Int. Each run creates another MVar.
HPtr Eco_Kernel_MVar_new();

/// Returns a Task that succeeds with the value in MVar `id` and leaves it there. While the MVar is empty, it parks.
HPtr Eco_Kernel_MVar_read(uint64_t id);

/// Returns a Task that takes the value out of MVar `id` and succeeds with it. While the MVar is empty, it parks.
///
/// If processes are parked to put a value, the MVar is offered the first one's value at once, so it can be full again
/// when this Task succeeds.
HPtr Eco_Kernel_MVar_take(uint64_t id);

/// Returns a Task that puts `value` into MVar `id` and succeeds with Unit. While the MVar is full, it parks.
///
/// Processes parked to read get the value, and then the first one parked to take it does. The MVar is left full only if
/// none was parked to take.
HPtr Eco_Kernel_MVar_put(uint64_t id, HPtr value);

// The variants of `put` for an Int, a Float or a Char keep the value raw, as its bits: neither the Task nor the MVar
// makes a heap object for it.

/// Returns the Task that `Eco_Kernel_MVar_put` describes, for the Int `value`.
HPtr Eco_Kernel_MVar_put_Int  (uint64_t id, int64_t  value);
/// Returns the Task that `Eco_Kernel_MVar_put` describes, for the Float `value`.
HPtr Eco_Kernel_MVar_put_Float(uint64_t id, double   value);
/// Returns the Task that `Eco_Kernel_MVar_put` describes, for the Char whose code point is the low 32 bits of
/// `value_raw`. The upper bits are ignored.
HPtr Eco_Kernel_MVar_put_Char (uint64_t id, uint64_t value_raw);

/// Returns a Task that destroys MVar `id` and succeeds with Unit, also when there is no such MVar. Processes parked on
/// it are never resumed.
HPtr Eco_Kernel_MVar_drop(uint64_t id);

//===----------------------------------------------------------------------===//
// Hash Module
//===----------------------------------------------------------------------===//

/// Returns the narrow hash of the String `str` from `seed`, any Int, as `Eco::Kernel::Hash::stringWithSeed` defines it.
/// The result is in [0, 2^26). That function takes the same arguments in the other order. Does not allocate on the Elm
/// heap.
int64_t Eco_Kernel_Hash_stringWithSeed(int64_t seed, HPtr str);

/// Returns the wide hash of the String `str` from `seed`, any Int, as `Eco::Kernel::Hash::string64` defines it. That
/// function takes the same arguments in the other order. Does not allocate on the Elm heap.
int64_t Eco_Kernel_Hash_string64(int64_t seed, HPtr str);

/// Returns the 128-bit hash of the contents of the Bytes value `bytes`, as a String of 32 lowercase hex digits.
/// `Eco::Kernel::Hash::bytes128Hex` defines the hash.
HPtr Eco_Kernel_Hash_bytes128(HPtr bytes);

/// Returns a String that identifies the build of the running executable: its build ID, or the same hash of its file if
/// it has none. It is empty if neither can be had. `Eco::Kernel::Hash::executableHashHex` says more.
HPtr Eco_Kernel_Hash_executableHash();

//===----------------------------------------------------------------------===//
// GC Module - explicit collections
//===----------------------------------------------------------------------===//

// Each Task succeeds with a String that is a JSON object reporting the collection. Its `kind` is `"minor"` or
// `"major"`, `collected` is always 1, and each other key is a field of `Elm::GCReport`, its name in camel case. If the
// report cannot be formatted, the object is `{"kind":"error"}`.

/// Returns a Task that runs a minor collection, one of the young objects, and succeeds with its report. Major
/// collections can follow in the same run, as `Elm::Allocator::collectMinor` says.
HPtr Eco_Kernel_GC_minorGC();

/// Returns a Task that runs a major collection, one of the old generation, and succeeds with its report. The run also
/// returns freed memory to the operating system, as `Elm::Allocator::collectMajorAndRelease` describes.
HPtr Eco_Kernel_GC_majorGC();

//===----------------------------------------------------------------------===//
// Registration of garbage collection roots
//===----------------------------------------------------------------------===//

// A value kept in C++ data is lost or left stale by a collection unless the collector is told where it is. The code
// that starts a program does so by calling `Eco_Kernel_register_all_gc_roots`, on a thread that has an Elm heap.

/// Makes the collector keep and update the values that MVars hold and those that processes are parked to put.
///
/// Further calls do nothing until the heap is reset. The first call after a reset, or the first run of an MVar Task if
/// that comes sooner, drops the MVars of the old heap and registers the new one.
void Eco_Kernel_MVar_register_gc_roots();
/// Calls `Eco_Kernel_MVar_register_gc_roots`, and then the hook of elm-kernel for its Order values if the program
/// contains it.
void Eco_Kernel_register_all_gc_roots();

//===----------------------------------------------------------------------===//
// NativeDriver Module - building and running compiled programs
//===----------------------------------------------------------------------===//

// The compiler writes a program as MLIR, an intermediate form. The first four Tasks pass it to a *driver*, a C function
// of `codegen/EcoNativeAPI.h` that builds a binary or a jar from it, or runs it. A program that contains only the
// stand-in for a driver gets the result -1 from it, and the Task then fails. A driver runs on the thread that runs the
// Task and blocks it. A Task here that fails does so with a String, not with an IO error tuple.

/// Returns a Task that builds a native binary at the path `outputPath` from the MLIR file at the path `mlirPath`, and
/// succeeds with Unit. The driver is `eco_native_lower_and_link`, which says what the settings and the root module's
/// name `rootModule` do.
///
/// If the driver returns another code than 0, the Task fails with
/// `Eco.NativeDriver.lowerAndLink: lowering/linking failed (rc=<code>)`.
HPtr Eco_Kernel_NativeDriver_lowerAndLink(int64_t optLevel, int64_t splitCodegen,
                                          int64_t parallelOpt, HPtr mlirPath,
                                          HPtr outputPath, HPtr rootModule);

/// Returns a Task that builds a native binary at the path `outputPath` from the MLIR in the Bytes value `bytes`, and
/// succeeds with Unit. The driver is `eco_native_lower_and_link_bytes`, which uses default settings.
///
/// The Task fails as that of `Eco_Kernel_NativeDriver_lowerAndLink` does, with the prefix
/// `Eco.NativeDriver.lowerAndLinkBytes: `. It also fails if `bytes` is empty, without calling the driver.
HPtr Eco_Kernel_NativeDriver_lowerAndLinkBytes(HPtr bytes, HPtr outputPath);

/// Returns a Task that builds a runnable jar at the path `jarPath` from the MLIR file at the path `mlirPath`, and
/// succeeds with Unit. The driver is `eco_jvm_lower_to_jar`. `rootModule` is not used.
///
/// The Task fails with `Eco.NativeDriver.lowerToJar: ` and the driver's message, or a message with its code if it gave
/// none.
HPtr Eco_Kernel_NativeDriver_lowerToJar(HPtr mlirPath, HPtr jarPath, HPtr rootModule);

/// Returns a Task that hands this process over to `eco-run`, a separate executable, to run the MLIR file at the path
/// `mlirPath`. The Task never succeeds: it fails with the reason if `eco-run` cannot be started, and otherwise the
/// process does not come back to it.
///
/// `eco-run` deletes the file at `mlirPath` once it has read it. The driver is `eco_native_run_jit`, which says how the
/// hand-over is done on each system and which other files are deleted. `optLevel` is a level code as defined there,
/// `programName` the name the program sees as its own, `cacheDir` the directory for cached compiled code, or the empty
/// String for no cache, and `guestArgs` a List of Strings, the program's arguments.
HPtr Eco_Kernel_NativeDriver_runJit(int64_t optLevel, HPtr mlirPath, HPtr programName,
                                    HPtr cacheDir, HPtr guestArgs);

/// Returns a Task that succeeds with the id of this process, an Int. It uses no driver.
HPtr Eco_Kernel_NativeDriver_processId();

/// Returns a Task that fails with the reason in a Windows build with the CMake option `ECO_RUN_WINDOWS` off, and
/// otherwise succeeds with Unit. It uses no driver and does not look for `eco-run`, so the Task of
/// `Eco_Kernel_NativeDriver_runJit` can still fail after it succeeds.
HPtr Eco_Kernel_NativeDriver_runSupported();

} // extern "C"

#endif // ECO_KERNEL_EXPORTS_H
