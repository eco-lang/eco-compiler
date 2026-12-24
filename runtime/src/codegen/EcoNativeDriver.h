//===- EcoNativeDriver.h - Library API for MLIR-to-native lowering -------===//
//
// A program written in Elm reaches the native back end as MLIR, and something has to turn that
// MLIR into a file that the operating system can run or load. This component is that step, as a
// library, so that a program that links it can produce native binaries itself instead of
// starting a separate compiler driver.
//
// The work has two halves. Lowering reads the MLIR, runs the passes of `EcoPipeline.h` on it,
// translates the result to LLVM IR and has the backend (`EcoBackend.h`) write object files. All
// of that happens in the calling process. Linking combines those object files with the runtime
// and kernel archives. The linker is a separate program, which is run as a child process.
//
// The extension of the output path decides what the compile functions produce. The comparison
// is case-sensitive. `.o` gives a relocatable object file, which is not linked with the
// archives. `.so` and `.node` give a shared library, which a host program loads and starts
// through the embedding entry point; a `.node` file is also a Node.js addon. Anything else
// gives an executable, whose `main()` comes from the standalone entry point. Because C's `main`
// belongs to the entry point, the Elm program's own `main` is renamed `eco_main`, in object
// files too.
//
// Only an executable is *closed-world*, meaning that nothing outside the program refers to its
// symbols except the entry point, which uses the program's `main` and `__eco_init_globals`. The
// lowering may then delete every function that those two cannot reach. In the other kinds,
// unknown code may use any symbol.
//
// A large program may be cut into *partitions*, which are lowered on several threads into one
// object file each. An executable is linked from all of them. An object file has to be a single
// file, so its partitions are joined by `relocatableLink`, on the platforms that have it. A
// shared library is not partitioned.
//
// Shared libraries can be linked on Linux only. macOS and Windows refuse them.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_NATIVE_DRIVER_H
#define ECO_NATIVE_DRIVER_H

#include <string>
#include <vector>

namespace eco {

class LoweringStats;

/// The settings for one lowering and link, apart from the input and output paths.
///
/// The defaults give an optimized build, with the number of partitions chosen automatically.
/// The numeric members stand for LLVM and backend enumerations. They are plain integers so that
/// this header does not include LLVM, and any value is accepted.
struct EcoNativeOptions {
    /// The LLVM optimization level, 0 to 3. A value above 3 is treated as 3.
    unsigned optLevel = 2;

    /// The requested number of partitions: 0 for automatic, 1 for none, or an explicit count,
    /// with the meaning `EcoBackendJob::splitCodegen` gives it. Shared libraries are never
    /// partitioned, and object files only where `kCanRelocatableLink` is true.
    unsigned splitCodegen = 0;

    /// How partitions are optimized: 1 for `ParallelOpt::Dev`, 2 for `ParallelOpt::Cgu`, and
    /// any other value for `ParallelOpt::None`. `EcoBackendJob::parallelOpt` says when the
    /// choice is ignored.
    unsigned parallelOpt = 2;

    /// Whether to write progress messages to standard error, among them the command line with
    /// which `linkExecutable` runs the linker, with its arguments separated by spaces and not
    /// quoted. The lowering may write some messages even when this is false, such as one for each
    /// RS4GC dump file.
    bool verbose = false;

    /// Where to write the LLVM IR as text just before RS4GC, the LLVM pass that records the live
    /// heap pointers at each call that may collect. Empty for no dump. When the program is
    /// partitioned before translation to LLVM IR, each partition writes its own file, named as
    /// `partitionDumpPath` says. A file that cannot be opened is reported on standard error, and
    /// the compilation goes on without it.
    std::string preRS4GCDumpPath;
    /// Where to write the LLVM IR as text just after RS4GC, in the same way. Empty for no dump.
    std::string postRS4GCDumpPath;

    /// The name of the program's root Elm module, stored in a shared library as the symbol
    /// `__eco_root_module`. Empty means that the symbol is not created. Other outputs ignore
    /// it.
    std::string rootModule;

    /// Where to record the time of each phase, or null for no timing. Not owned. It is used
    /// only during the call, which never prints it.
    LoweringStats *stats = nullptr;

    /// Whether to link an executable with `--gc-sections`, which drops the sections that
    /// nothing refers to.
    ///
    /// Nothing refers to `.llvm_stackmaps` either, and the collector needs it to find the roots on
    /// the stack, so a linker script that keeps it is passed as well. If that script cannot be
    /// created, a warning is printed and `--gc-sections` is left out. Only the Linux link reads
    /// this, and not for a shared library.
    bool gcSections = false;
};

/// Registers LLVM's native target with its assembly printer and parser, and sets eco's default
/// code generation options with `setDefaultCodegenOptions`.
///
/// Only the first call has an effect. The flag that records it is not synchronized, so the
/// first call must have returned before another thread calls this function.
void initializeLLVMNativeTarget();

/// Compiles the MLIR in the file at `mlirPath` into the kind of file that the extension of
/// `outputPath` asks for, as the file comment describes. On Linux, a path that ends in `.node` also
/// gets the JavaScript loader that `linkExecutable` describes, which replaces any file of that
/// name. Returns 0 on success, and 1 on failure with the reason written to standard error. After a
/// failure, a file that was already at `outputPath` may be gone or overwritten.
///
/// The input is anything that `loadProgramModule` reads: MLIR text, bytecode, or a bundle of
/// fragments. The `mlirPath` `-` means standard input.
///
/// The call begins with `initializeLLVMNativeTarget`, so that function's rule about the first
/// call applies here too.
int compileMlirFileToExecutable(const std::string &mlirPath,
                                const std::string &outputPath,
                                const EcoNativeOptions &opts);

/// Compiles the `mlirLen` bytes of MLIR at `mlirBytes` into the kind of file that the extension of
/// `outputPath` asks for, as `compileMlirFileToExecutable` does for a file. The bytes are read only
/// during the call, and `mlirBytes` must not be null.
int compileMlirBytesToExecutable(const char *mlirBytes, size_t mlirLen,
                                  const std::string &outputPath,
                                  const EcoNativeOptions &opts);

/// Links the one object file `objectFile` into `outputPath`, as the overload that takes several
/// object files does.
int linkExecutable(const std::string &objectFile,
                   const std::string &outputPath,
                   const EcoNativeOptions &opts,
                   bool sharedLib = false);

#if defined(_WIN32)
/// Whether `relocatableLink` can work on this platform. It is false on Windows, where that function
/// always fails, and true everywhere else.
inline constexpr bool kCanRelocatableLink = false;
#else
/// Whether `relocatableLink` can work on this platform; see the Windows definition above.
inline constexpr bool kCanRelocatableLink = true;
#endif

/// Joins `objectFiles` into the one relocatable object file `outputPath`, by running a linker
/// with `-r` and waiting for it. The runtime and kernel archives are not linked in. The input
/// files are not deleted.
///
/// Returns 0 on success, and 1 on failure with the reason written to standard error. If the
/// linker fails, the file at `outputPath` is removed. On Windows the call always fails. On
/// macOS it needs the clang that `xcrun` finds.
int relocatableLink(const std::vector<std::string> &objectFiles,
                    const std::string &outputPath);

/// Links `objectFiles` with the runtime and kernel archives into `outputPath`: an executable,
/// or a shared library when `sharedLib` is true. Returns 0 on success, and 1 on failure with
/// the reason written to standard error.
///
/// The linker runs as a child process, and the call waits for it. The object files are not
/// deleted. Of `opts`, only `verbose` and `gcSections` are used.
///
/// A shared library gets the embedding entry point in place of `main()`, and also the Node.js
/// addon code when `outputPath` ends in `.node`. On macOS and Windows a shared library is
/// refused.
///
/// On Linux, a successful link to a path that ends in `.node` also writes a CommonJS loader beside
/// it, under the same name with the extension `.js`, replacing any file already there. If the
/// loader cannot be opened for writing, that is not reported, and the call still succeeds. An error
/// while writing it can end the process.
int linkExecutable(const std::vector<std::string> &objectFiles,
                   const std::string &outputPath,
                   const EcoNativeOptions &opts,
                   bool sharedLib = false);

} // namespace eco

#endif // ECO_NATIVE_DRIVER_H
