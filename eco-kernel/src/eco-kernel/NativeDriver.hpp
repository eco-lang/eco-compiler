//===- NativeDriver.hpp - Eco kernel module: MLIR -> native driver bridge -===//
//
// The Eco compiler is an Elm program, but the code that turns its MLIR output into a native binary or a jar, or that
// starts a program from it, is C++. The Elm module `Eco.NativeDriver` is how the compiler reaches that code, and this
// component is the C++ side of that module when the compiler is itself a native program. A compiler hosted by
// JavaScript or by the JVM has other versions of these kernels.
//
// The work is done by four C functions, called the drivers here, that the runtime's `codegen/EcoNativeAPI.h` declares:
// `eco_native_lower_and_link`, `eco_native_lower_and_link_bytes`, `eco_jvm_lower_to_jar` and `eco_native_run_jit`. The
// first four functions below each wrap one of them in an Elm Task. The other two are small Tasks that `eco run`, the
// command that compiles a program and runs it at once, needs besides, and they call no driver.
//
// Calling a function here only makes a Task. The work is done each time the Task runs, on the eco thread, the one that
// runs Elm code, and that thread is blocked until the driver returns.
//
// A program can contain this component and not the working drivers. It then has stand-ins that do no work and return
// -1, so a Task that calls one fails. This is decided for each driver separately, and `EcoNativeAPI.h` says when it
// happens.
//
// Elm values are passed and returned as the 64-bit words that `ExportHelpers.hpp` describes. Every function here is a
// GC point, a call that may run a collection, so a word the caller holds unrooted is stale after it. The returned word
// is not rooted either. A driver is given a String as NUL-terminated text, so it sees only what comes before the first
// NUL character, and it is given only the low 32 bits of an Int.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_NATIVE_DRIVER_KERNEL_HPP
#define ECO_NATIVE_DRIVER_KERNEL_HPP

#include <cstdint>

namespace Eco::Kernel::NativeDriver {

/// Returns a Task that compiles the MLIR file at the String `mlirPath` into a native binary at the String `outputPath`
/// and succeeds with Unit.
///
/// The String `rootModule` is the name of the program's root module. `eco_native_lower_and_link` says what it is used
/// for and which kind of binary `outputPath` asks for. The Ints `optLevel`, `splitCodegen` and `parallelOpt` set the
/// fields of the same names in `eco::EcoNativeOptions`, which says what their values mean. The value -1 keeps the
/// driver's default for that setting.
///
/// If the driver returns a code other than 0, the Task fails with the String
/// `Eco.NativeDriver.lowerAndLink: lowering/linking failed (rc=<code>)`. The reason is not in it: the working driver
/// writes that to standard error, and the stand-in, whose code is -1, writes nothing.
uint64_t lowerAndLink(int64_t optLevel, int64_t splitCodegen,
                      int64_t parallelOpt, uint64_t mlirPath,
                      uint64_t outputPath, uint64_t rootModule);

/// Returns a Task that does what the Task of `lowerAndLink` does, with the MLIR in the Bytes value `bytes` instead of
/// in a file. It passes no root module name and no settings, so the driver's defaults apply.
///
/// Its failure message begins with `Eco.NativeDriver.lowerAndLinkBytes:` instead. Empty `bytes` make the Task fail
/// without calling the driver, with a message that says the MLIR is empty.
uint64_t lowerAndLinkBytes(uint64_t bytes, uint64_t outputPath);

/// Returns a Task that compiles the MLIR file at the String `mlirPath` to a jar at the String `jarPath` and succeeds
/// with Unit. The jar includes Eco's JVM runtime, which the driver finds as `eco_jvm_lower_to_jar` describes for a call
/// that names no runtime jar.
///
/// The String `rootModule` has no effect. It is there so that the String arguments match those of `lowerAndLink`.
///
/// If the driver returns a code other than 0, the Task fails with a String that is `Eco.NativeDriver.lowerToJar: `
/// followed by the driver's reason, cut to fit in 64 KiB. The stand-in gives a reason too: that this eco was built
/// without the JVM backend. If the driver gives none, the String names the code instead.
uint64_t lowerToJar(uint64_t mlirPath, uint64_t jarPath, uint64_t rootModule);

/// Returns a Task that hands this process over to `eco-run`, a separate program that runs the MLIR file at the String
/// `mlirPath`. The Task never succeeds: if the hand-over works, this process does not come back from it.
///
/// `eco_native_run_jit` describes the hand-over. On POSIX systems `eco-run` replaces this process. On Windows it is a
/// child, and this process waits for it and ends with its exit code. That function also says where `eco-run` is looked
/// for and which files are deleted, the one at `mlirPath` included.
///
/// `programName` is a String, the name the program sees as its `argv[0]`, and an empty one leaves the choice to
/// `eco-run`. The List of Strings `guestArgs` holds the program's other arguments. The String `cacheDir` is the
/// directory of `eco-run`'s cache of compiled code, and an empty one means no cache. The Int `optLevel` is a level from
/// 0 to 3, -2 for `eco-run`'s `--optimize`, or -1 to send no level.
///
/// The Task fails with a String that says why `eco-run` could not be found or started, cut to fit in 4 KiB, or, with
/// the stand-in, that the program does not link the native driver.
uint64_t runJit(int64_t optLevel, uint64_t mlirPath, uint64_t programName,
                uint64_t cacheDir, uint64_t guestArgs);

/// Returns a Task that succeeds with the operating system's id of this process, as an Int.
uint64_t processId();

/// Returns a Task that succeeds with Unit if this build may start `eco-run`, and otherwise fails with the reason as a
/// String. Only a Windows build with the CMake option `ECO_RUN_WINDOWS`, on by default, turned off is refused.
///
/// It does not look for `eco-run` or test for the working driver, so `runJit` can still fail after it succeeds.
uint64_t runSupported();

} // namespace Eco::Kernel::NativeDriver

#endif // ECO_NATIVE_DRIVER_KERNEL_HPP
