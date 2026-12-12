//===- EcoNativeAPI.h - C ABI bridge for Elm-side kernel intrinsics ------===//
//
// A program can lower eco-dialect MLIR to a native binary in-process (the
// final link still runs an external linker), or to a jar, and this header is
// the C interface it does that through. It declares three functions with C
// linkage, two native ones taking the MLIR in a file or in memory and a JVM
// one, so that code outside the codegen library, such as the C++ kernel
// functions behind the Elm module `Eco.NativeDriver`, can call them.
//
// Two definitions of each exist and the linker chooses.
// `EcoNativeDriverStatic` defines the two native functions and
// `EcoJvmDriverStatic` the JVM one, and they do the work.
// `eco_native_stub.cpp`, which is linked into `EcoEntryStatic` and
// `EcoEmbedStatic`, defines all three as weak symbols that return -1. A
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

#ifdef __cplusplus
}
#endif

#endif // ECO_NATIVE_API_H
