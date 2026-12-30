//===- eco-jvmc.cpp - Eco dialect to JVM bytecode ---------------------------===//
//
// `eco-jvmc` turns one MLIR program into a jar from the command line, so that the
// compiler's JVM back end can be used without linking it into another program. It
// can also print the program between two stages of that work:
//
//   eco-jvmc <in.mlir> -o <out> [--emit=jar|classes|eco-mlir|jvm-mlir|jvm-stack-mlir]
//            [--classes-dir d] [--main-class Name] [--emit-map f] [--class-path cp]
//            [--bundle-runtime eco-runtime.jar] [--kernel-twins f] [--method-stats]
//
// It only reads the options and prints the messages. The work, its stages and
// what each option means are described in EcoJvmDriver.h, at `JarJob` and
// `lowerFileToJar`. For `eco make --output=x.jar`, the native `eco` calls that
// function in its own process. The Eco compiler hosted by JavaScript or by a JVM
// runs this tool instead.
//
// The input is a program in the `eco` dialect, which may also use `func`, `arith`
// and `scf`, or one already in the `jvm` dialect. `JarJob::input` gives the forms
// of file that are read.
//
// A jar made from an `eco` program needs the runtime jar, eco-runtime.jar, to
// run. `--bundle-runtime` copies that jar's entries, except its manifest and
// directories, into the output, so that `java -jar out.jar` works with no other
// jar. `--class-path` writes the manifest's `Class-Path`, which names other jars
// and directories that Java is to load classes from. The two options can be used
// together.
//
// The three `mlir` values of `--emit` print the program as MLIR and make no jar.
// They write to the `-o` file, or to standard output if that is missing or `-`.
//
// The errors, warnings and statistics that the lowering reports go to standard
// error, each message with `eco-jvmc: ` in front. MLIR's own diagnostics, such as
// the place of a syntax error, are left to MLIR's default handler, which prints
// errors without that prefix and drops warnings. The exit status is 0 on success
// and 1 if the lowering reports a failure.
//
//===----------------------------------------------------------------------===//

#include "EcoJvmDriver.h"

#include <cstdlib>

#include "llvm/Support/CommandLine.h"
#include "llvm/Support/InitLLVM.h"
#include "llvm/Support/raw_ostream.h"

namespace cl = llvm::cl;

// The options. Each fills the member of `JarJob` that `main` copies it to, and has the same default as that member.
// The comments below add only what the help text leaves out. With `--emit=eco-mlir`, the options for the conversion
// and the later stages do not change what is printed, but a kernel twin table that cannot be loaded is still an
// error.

/// `-` is standard input. `JarJob::input` gives the forms of file that are read.
static cl::opt<std::string> input_file(cl::Positional, cl::desc("<input .mlir>"), cl::Required);
/// The output that `--emit` selects: a jar, a directory for `classes`, or a file of MLIR text. It may be left out if
/// `--classes-dir` is given or MLIR is printed.
static cl::opt<std::string> output_file("o", cl::desc("Output jar"), cl::value_desc("file"));
/// Has no effect if `--emit` selects MLIR.
static cl::opt<std::string> classes_dir("classes-dir", cl::desc("Also write the jar's entries under this directory"),
                                        cl::value_desc("dir"));
/// For an input in the `jvm` dialect, the module's attribute `jvm.main_class` replaces this name if it is present.
static cl::opt<std::string> main_class("main-class", cl::desc("Main class (binary or internal name)"),
                                       cl::init("eco/program/Main"));
/// The map also lists the closure classes. It is an error to ask for one if the input is in the `jvm` dialect. For an
/// `eco` input, `--emit=eco-mlir` ignores the option.
static cl::opt<std::string> emit_map("emit-map", cl::desc("Write the symbol map (MLIR symbol -> class.method)"),
                                     cl::value_desc("file"));
/// A list of relative URLs separated by spaces. Has no effect if `--emit` selects MLIR.
static cl::opt<std::string> class_path("class-path", cl::desc("Class-Path manifest attribute of the jar"),
                                       cl::init(""));
/// The manifest and directories are not copied, and an entry with the name of one of the program's classes is an error.
/// If `--emit` selects MLIR, nothing is copied, but the kernel twin table may still be read from this file.
static cl::opt<std::string> bundle_runtime("bundle-runtime",
                                           cl::desc("Copy the entries of this stored eco-runtime.jar into the jar"),
                                           cl::value_desc("jar"), cl::init(""));
/// A kernel twin is a variant of a kernel method that takes or returns an Int, Float or Char as a raw value instead of
/// a boxed one. A file is read as a jar if its name ends in `.jar`, and otherwise as a table. That holds for the
/// `--bundle-runtime` file too when the table is looked for there.
static cl::opt<std::string> kernel_twins(
    "kernel-twins",
    cl::desc("Kernel twin table: a .tsv, or a runtime jar holding META-INF/eco/kernel-twins.tsv; 'none' for no "
             "twins (default: the --bundle-runtime jar's table, if any)"),
    cl::value_desc("file"));
/// Has no effect if `--emit` selects MLIR.
static cl::opt<bool> stats("method-stats", cl::desc("Print class count, the time per pipeline stage and the largest methods to stderr"));
/// For an `eco` input, `eco-mlir` is the program just before its conversion to the `jvm` dialect, `jvm-mlir` is the
/// program after the conversion and `jvm-peephole`, in SSA form, and `jvm-stack-mlir` is the program after
/// `jvm-stackify` too, in stack form. An input in the `jvm` dialect is not converted: `eco-mlir` prints it as it was
/// loaded, and its methods that are in stack form already stay as they are.
static cl::opt<std::string> emit("emit", cl::desc("jar | classes | eco-mlir (after the eco rewrites) | jvm-mlir | jvm-stack-mlir"), cl::init("jar"));

/// The bytes are an estimate of the initialiser's bytecode. 0 stands for the conversion's own default,
/// `ConvertOptions::literal_split_bytes` (EcoToJvmModule.h). A test can give a small value to have the literals of a
/// small program split.
static cl::opt<unsigned> literal_split_bytes("literal-split-bytes", cl::Hidden,
                                             cl::desc("Split a class's literal initialiser above this many bytes (tests)"),
                                             cl::init(0));

/// The estimated size, in bytes of bytecode, above which a method that has loops for list operations expanded in it
/// is converted again with loops moved to helper methods. `ConvertOptions::arm_budget` (EcoToJvmModule.h) says when
/// the result is kept.
static cl::opt<unsigned> arm_budget(
    "arm-budget", cl::Hidden,
    cl::desc("Template-outlining budget in bytecode bytes (JVM_CGEN_014; default 8000, HotSpot's HugeMethodLimit; 0: off)"),
    cl::init(8000));

/// Lowers the input as the options ask, prints the messages of the report, and returns the exit status. If LLVM's
/// parser refuses the options, for example because one is unknown, it prints the error and ends the process. It
/// accepts any value for `--emit`, and the lowering reports one that is not known.
int main(int argc, char **argv) {
    llvm::InitLLVM init_llvm(argc, argv);
    cl::ParseCommandLineOptions(argc, argv, "Eco dialect to JVM bytecode\n");

    eco::jvm::JarJob job;
    job.input = input_file;
    job.output = output_file;
    job.classes_dir = classes_dir;
    job.main_class = main_class;
    job.emit_map = emit_map;
    job.class_path = class_path;
    job.bundle_runtime = bundle_runtime;
    job.kernel_twins = kernel_twins;
    job.method_stats = stats;
    job.emit = emit;
    job.literal_split_bytes = literal_split_bytes;
    job.arm_budget = arm_budget;
    eco::jvm::JarJobReport report;
    bool ok = eco::jvm::lowerFileToJar(job, report);
    for (const std::string &w : report.warnings) {
        llvm::errs() << "eco-jvmc: warning: " << w << "\n";
    }
    for (const std::string &s : report.stats) {
        llvm::errs() << "eco-jvmc: " << s << "\n";
    }
    for (const std::string &e : report.errors) {
        llvm::errs() << "eco-jvmc: " << e << "\n";
    }
    return ok ? 0 : 1;
}
