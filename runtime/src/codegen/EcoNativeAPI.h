//===- EcoNativeAPI.h - C interface to the native, JVM and run drivers ----===//
//
// The Eco compiler is itself an Elm program, and the code that turns its MLIR
// output into something that runs is C++ built on LLVM. This header is the C
// interface between the two: it lets C++ code that includes no MLIR or LLVM
// header ask for a compiled program to be built or run.
//
// The kernel functions behind the Elm module `Eco.NativeDriver` do not include
// this header. `eco-kernel/src/eco-kernel/NativeDriver.cpp` declares the same
// functions again, so a signature changed here must be changed there too. The
// functions have C linkage, so a mismatch does not stop the program linking.
//
// There are three things to ask for. The program can be built into a native
// binary, from a file or from memory. It can be built into a jar for the JVM.
// Or it can be run at once: the calling process gives way to `eco-run`, a
// separate program that compiles the MLIR in memory and runs it.
//
// The drivers that do this work are large, and a program that can call these
// functions need not contain them. Each function therefore has two
// definitions. The working ones are in the libraries `EcoNativeDriverStatic`
// (building native binaries, and running) and `EcoJvmDriverStatic` (jars).
// `eco_native_stub.cpp`, which is part of `EcoEntryStatic` and
// `EcoEmbedStatic` among others, holds weak stand-ins for all four, which do
// no work and return -1. A program that has only the stand-in for a function
// still links, and learns at run time, from the -1, that the working definition
// is missing.
//
// A program can link a driver library and still have the stand-ins for some or
// all of these functions. A stand-in already satisfies the reference, so the
// linker may never take the working definition from the library.
//
// Strings are NUL-terminated. The functions use the strings and buffers they
// are given only during the call and keep none of them.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_NATIVE_API_H
#define ECO_NATIVE_API_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/// Compiles the MLIR in the file at `mlirPath`, text or bytecode, into a
/// native binary at `outputPath`. Returns 0 on success, 1 on failure with the
/// reason written to standard error, and -1, writing nothing, when the program
/// has only the stand-in for this function.
///
/// Neither path may be null. The `mlirPath` `-` means standard input. After a
/// failure, a file that was already at `outputPath` may be gone or overwritten.
///
/// The extension of `outputPath` decides the kind of binary: `.o` gives an
/// object file, `.so` or `.node` a shared library, and anything else an
/// executable. Shared libraries can be built only on Linux. After linking a
/// `.node` file the call also writes a JavaScript loader beside it, under the
/// same name with the extension `.js`, replacing any file already there. If the
/// loader cannot be opened for writing, that is not reported and the call still
/// succeeds, but an error while writing it ends the process.
///
/// Unless the output is an object file compiled in one piece, the call starts
/// an external linker and waits for it. In an Eco built with the CMake option
/// `ECO_BUNDLE_NATIVE_OUTPUT` turned off, the working definition refuses every
/// request, which counts as a failure and returns 1.
///
/// `rootModule` is the name of the program's root Elm module, and may be null
/// or empty. A shared library stores a non-empty name as the symbol
/// `__eco_root_module`; other outputs ignore it.
///
/// `optLevel`, `splitCodegen` and `parallelOpt` set the fields of the same
/// names in `eco::EcoNativeOptions`, which says what their values mean. A
/// negative value leaves the field at its default.
///
/// The first call to the native driver in a process must not overlap another,
/// because it registers LLVM's target as `eco::initializeLLVMNativeTarget`
/// describes.
int eco_native_lower_and_link(const char *mlirPath, const char *outputPath,
                              const char *rootModule, int optLevel,
                              int splitCodegen, int parallelOpt);

/// Compiles the `mlirLen` bytes of MLIR at `mlirBytes`, text or bytecode, into
/// a native binary at `outputPath`. The result, the kinds of output and the
/// rule about the first call are those of `eco_native_lower_and_link`. Neither
/// `mlirBytes` nor `outputPath` may be null, and the bytes need no NUL after
/// them.
///
/// No root module name or settings can be given: the defaults of
/// `eco::EcoNativeOptions` apply.
int eco_native_lower_and_link_bytes(const char *mlirBytes, size_t mlirLen,
                                    const char *outputPath);

/// Compiles the MLIR in the file at `mlirPath`, text or bytecode, to JVM
/// classes and writes them to a jar at `jarPath`. Returns 0 on success, 1 on
/// failure, and -1 when the program has only the stand-in for this function. A
/// null `mlirPath` or `jarPath` is a failure. The `mlirPath` `-` means standard
/// input.
///
/// If the result is not 0, any file already at `jarPath` is unchanged. The jar
/// is first written to a file named `jarPath` plus `.tmp`, overwriting any file
/// of that name, and a failed write can leave that file behind. Missing parent
/// directories of `jarPath` are created before the jar is written.
///
/// The jar runs on its own: the files in Eco's runtime jar, apart from its
/// manifest, are copied into it, and for MLIR in the `eco` dialect its main
/// class is `eco.program.Main`. Its entries carry a fixed time stamp, not the
/// time of the build.
///
/// `runtimeJar` is the path of the runtime jar. When it is null or empty, the
/// path is the value of the environment variable `ECO_JVM_RUNTIME_JAR` if that
/// is set and not empty. Otherwise `eco::config::resolveFile` chooses it, and in
/// an installed Eco it is normally `lib/eco-runtime/jvm/eco-runtime.jar`. Having
/// no file at the chosen path is a failure.
///
/// `errBuf` receives the reason when the result is not 0, and an empty string
/// when it is 0. It has room for `errBufLen` bytes, and the text is cut short
/// to fit and always NUL-terminated. Nothing is written if `errBuf` is null or
/// `errBufLen` is 0. With the result 1, each error starts on a new line with
/// `eco-jvmc: `. Warnings go to standard error.
int eco_jvm_lower_to_jar(const char *mlirPath, const char *jarPath,
                         const char *runtimeJar, char *errBuf,
                         size_t errBufLen);

/// Runs the program in the MLIR file at `mlirPath` by handing this process
/// over to `eco-run`. Returns only on failure.
///
/// The C and C++ standard output streams are flushed before the hand-over, but
/// this process's exit handlers do not run when it succeeds. On POSIX systems
/// `eco-run` takes the process over, keeping its id, environment, working
/// directory and standard streams. The other threads of this process end at
/// that point, so work they must complete has to be finished before the call.
/// `eco-run` starts with no signal blocked and with SIGPIPE at its default
/// action. On Windows `eco-run` is a child process with the same standard
/// streams; this process waits for it and then ends with its exit code.
///
/// `eco-run` is the program named by the environment variable `ECO_RUN` if
/// that is set and not empty, with no other place tried if it cannot be
/// executed. Otherwise it is the `eco-run` beside this executable, or failing
/// that the one in the build tree, if this executable is inside that tree.
///
/// `eco-run` is told to delete the file at `mlirPath` once it has read it. The
/// path must not start with `-`, which `eco-run` would take for an option. A
/// null `mlirPath` is passed on as an empty string.
///
/// Before the hand-over, this function also deletes other files, meant to be
/// those that earlier runs left behind. It goes by name and age. The prefix is
/// the file name in `mlirPath` up to and including its last `-`. Another file
/// in the same directory is deleted if its name is that prefix, then digits,
/// then `.mlir`, and it was last modified more than a day ago. If the file name
/// in `mlirPath` has no `-`, nothing is deleted. The files stay deleted if
/// `eco-run` then cannot be started.
///
/// `programName` is the name the program sees as its own (`argv[0]`); null or
/// empty leaves the choice to `eco-run`. `cacheDir` is the directory of
/// `eco-run`'s cache of compiled code; null or empty means no cache.
/// `guestArgs` holds the `guestArgCount` arguments for the program, and a null
/// element is passed as an empty string. `guestArgs` may be null if
/// `guestArgCount` is 0.
///
/// `optLevel` chooses how `eco-run` optimizes. From 0 up it is the level,
/// passed as `-O<n>`, and a level above 3 counts as 3. The value -2 passes
/// `--optimize`, `eco-run`'s optimized mode. Any other negative value passes
/// no level, which gives `eco-run`'s development mode.
/// `eco::run::chooseRunLevel` says what the two modes do.
///
/// The result is -1 when the program has only the stand-in for this function,
/// -2 when `eco-run` is not found, and -3 when it cannot be started or this is
/// a Windows build with the CMake option `ECO_RUN_WINDOWS`, on by default,
/// turned off. For -2 and -3 the reason, without a trailing newline, is written
/// to `errBuf`, cut short to fit in `errBufLen` bytes and NUL-terminated.
/// Nothing is written for -1, or if `errBuf` is null or `errBufLen` is 0.
int eco_native_run_jit(const char *mlirPath, const char *programName,
                       const char *cacheDir, int optLevel,
                       const char *const *guestArgs, size_t guestArgCount,
                       char *errBuf, size_t errBufLen);

#ifdef __cplusplus
}
#endif

#endif // ECO_NATIVE_API_H
