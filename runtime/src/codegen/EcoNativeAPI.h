//===- EcoNativeAPI.h - C ABI bridge for Elm-side kernel intrinsics ------===//
//
// A program can lower eco-dialect MLIR to a native binary in-process (the
// final link still runs an external linker), or to a jar, or hand it to
// eco-run, which runs it in memory, and this header is the C interface it
// does that through. It declares four functions with C linkage, two native
// ones taking the MLIR in a file or in memory, a JVM one, and the one behind
// `eco run`, so that code outside the codegen library, such as the C++ kernel
// functions behind the Elm module `Eco.NativeDriver`, can call them.
//
// Two definitions of each exist and the linker chooses.
// `EcoNativeDriverStatic` defines the two native functions and
// `eco_native_run_jit`, and `EcoJvmDriverStatic` the JVM one, and they do the
// work. `eco_native_stub.cpp`, which is linked into `EcoEntryStatic` and
// `EcoEmbedStatic`, defines all four as weak symbols that return -1. A
// binary that links a driver gets the driver's definitions; one that does not
// still links, and a call returns -1 at run time. This header adds no linkage
// attribute of its own.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_NATIVE_API_H
#define ECO_NATIVE_API_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// Lowers the MLIR in the file at `mlirPath` and links it into a native
// binary at `outputPath`. Returns 0 on success and nonzero on failure.
//
// The file may hold MLIR text or bytecode. The kind of binary follows from
// the extension of `outputPath`: `.o` gives an object file, `.so` or `.node`
// a shared library, and anything else an executable. `rootModule`, which may
// be null or empty, is the name of the program's root Elm module; when it is
// non-empty and the output is a shared library, the name is stored in the
// binary as the symbol `__eco_root_module`, and otherwise it is ignored. The
// driver's errors are written to standard error. The stub definition returns
// -1 without doing anything.
//
// The last three arguments are the `eco::EcoNativeOptions` fields of the
// same names: `optLevel` 0 to 3 (above 3 is 3), `splitCodegen` 0 for
// automatic, 1 for none or a partition count, and `parallelOpt` 0 for the
// None tier, 1 for Dev and 2 for Cgu. A negative value leaves that field at
// its default.
int eco_native_lower_and_link(const char *mlirPath, const char *outputPath,
                              const char *rootModule, int optLevel,
                              int splitCodegen, int parallelOpt);

// Lowers the `mlirLen` bytes of MLIR at `mlirBytes` and links them into a
// native binary at `outputPath`, as `eco_native_lower_and_link` does for a
// file, except that no root module name or settings can be given: it
// lowers with the default `eco::EcoNativeOptions`. The bytes are read only
// during the call.
int eco_native_lower_and_link_bytes(const char *mlirBytes, size_t mlirLen,
                                    const char *outputPath);

// Lowers the eco MLIR file at `mlirPath` (text or bytecode) to JVM classes
// and writes a self-contained runnable jar at `jarPath`
// (plans/jvm-phase2-08-driver.md): Main-Class eco.program.Main, the entries
// of the stored runtime jar copied in, deterministic bytes (JVM_CGEN_007).
// `runtimeJar` names the runtime jar; null or empty finds it as
// `jvm/EcoJvmNativeAPI.cpp` says (ECO_JVM_RUNTIME_JAR, then
// lib/eco-runtime/jvm/eco-runtime.jar through the runtime-file resolver).
//
// Returns 0 on success, 1 when the lowering failed and -1 when this binary
// has no JVM lowering. On failure the reason, one `eco-jvmc: <message>` line
// per error, is written NUL-terminated (truncated to fit) into `errBuf` of
// capacity `errBufLen` when that is non-null. Lowering warnings go to
// standard error. The definition is `EcoJvmDriverStatic`'s; the weak stub
// returns -1 and writes an empty message.
int eco_jvm_lower_to_jar(const char *mlirPath, const char *jarPath,
                         const char *runtimeJar, char *errBuf,
                         size_t errBufLen);

// Replaces the process with eco-run running the program in the MLIR file at
// `mlirPath` (plans/eco-run-jit-09-cli.md, invariant ExecHandOver). eco-run is
// found as `ECO_RUN`, then beside this executable, then at the build-tree path
// when this executable is inside that build tree. Its command line is
// `-O<optLevel> --program-name=<programName>`, then `--cache-dir=<cacheDir>`
// when `cacheDir` is non-empty and `--no-cache` otherwise, then
// `--delete-input <mlirPath> --` and the `guestArgCount` strings of
// `guestArgs`; a level above 3 is 3. Two negative level codes: -2 sends
// `--optimize` in the place of `-O<optLevel>` (eco-run then starts every unit
// at -O0 and lowers hot units again at -O2, or lowers every unit at -O2 when
// tiering is off; the front end sends it for an optimized-mode build at the
// mode's default level, `Terminal.Make.runLevel`), and any other negative
// value leaves the level out (the front end sends -1 for a dev-mode build at
// the mode's default level: eco-run then runs its dev mode, which tiers from
// -O0 the same way, or lowers every unit at -O0 when tiering is off). Nothing
// else about lowering is passed: eco-run lowers each unit on first call, on
// its automatic thread count. Before the hand-over it removes hand-off files
// of the same root older than a day.
//
// POSIX: the process is replaced in place (execv; posix_spawn with
// POSIX_SPAWN_SETEXEC on macOS) after the streams are flushed, with an empty
// signal mask and SIGPIPE at SIG_DFL. Windows: refused (-3, "eco run is not
// supported on Windows yet") when built with ECO_RUN_WINDOWS=OFF; with it ON
// (the default), eco-run is spawned with the standard handles inherited,
// waited for, and this process ends with its exit code.
//
// Returns only on failure: -1 when no native driver is linked (the stub), -2
// when eco-run is not found, -3 when it cannot be started or is refused. A
// message without a trailing newline is written to `errBuf` (truncated to
// `errBufLen - 1` bytes and NUL-terminated) when that is non-null; the stub
// writes nothing.
int eco_native_run_jit(const char *mlirPath, const char *programName,
                       const char *cacheDir, int optLevel,
                       const char *const *guestArgs, size_t guestArgCount,
                       char *errBuf, size_t errBufLen);

#ifdef __cplusplus
}
#endif

#endif // ECO_NATIVE_API_H
