//===- eco-jvmc.cpp - Eco dialect to JVM bytecode ---------------------------===//
//
//   eco-jvmc <in.mlir> -o <out> [--emit=jar|classes|jvm-mlir|jvm-stack-mlir]
//            [--classes-dir d] [--main-class Name] [--emit-map f] [--class-path cp]
//            [--bundle-runtime eco-runtime.jar] [--method-stats]
//
// Parses an eco-dialect module (bytecode or text) with the eco, func, arith
// and scf dialects, verifies it, and runs the JVM pipeline (README.md,
// "Pipeline"): convert-eco-to-jvm (SSA-form `jvm` dialect), then per class
// jvm-peephole, jvm-stackify, verification and the emitter; it writes a jar
// whose Main-Class starts the program on eco-runtime.jar; with
// --bundle-runtime the runtime's entries are copied into the jar, so
// `java -jar out.jar` runs it alone (E10). The work is EcoJvmDriver.h's
// lowerFileToJar, which `eco make --output=x.jar` also runs in process. Errors
// go to stderr as `eco-jvmc: <message>`, one per line, and the exit status is 1.
//
// --emit=classes writes the class files under the -o directory; --emit=jvm-mlir prints the module
// after the conversion and jvm-peephole (SSA form), --emit=jvm-stack-mlir after jvm-stackify (stack
// form; -o file, default stdout). A module whose top level holds jvm.class ops is jvm-dialect input
// and continues the same pipeline after the conversion (stack-form methods pass through unchanged).
//
//===----------------------------------------------------------------------===//

#include "EcoJvmDriver.h"

#include <cstdlib>

#include "llvm/Support/CommandLine.h"
#include "llvm/Support/InitLLVM.h"
#include "llvm/Support/raw_ostream.h"

namespace cl = llvm::cl;

static cl::opt<std::string> input_file(cl::Positional, cl::desc("<input .mlir>"), cl::Required);
static cl::opt<std::string> output_file("o", cl::desc("Output jar"), cl::value_desc("file"));
static cl::opt<std::string> classes_dir("classes-dir", cl::desc("Also write the jar's entries under this directory"),
                                        cl::value_desc("dir"));
static cl::opt<std::string> main_class("main-class", cl::desc("Main class (binary or internal name)"),
                                       cl::init("eco/program/Main"));
static cl::opt<std::string> emit_map("emit-map", cl::desc("Write the symbol map (MLIR symbol -> class.method)"),
                                     cl::value_desc("file"));
static cl::opt<std::string> class_path("class-path", cl::desc("Class-Path manifest attribute of the jar"),
                                       cl::init(""));
static cl::opt<std::string> bundle_runtime("bundle-runtime",
                                           cl::desc("Copy the entries of this stored eco-runtime.jar into the jar"),
                                           cl::value_desc("jar"), cl::init(""));
static cl::opt<std::string> kernel_twins(
    "kernel-twins",
    cl::desc("Kernel twin table: a .tsv, or a runtime jar holding META-INF/eco/kernel-twins.tsv; 'none' for no "
             "twins (default: the --bundle-runtime jar's table, if any)"),
    cl::value_desc("file"));
static cl::opt<bool> stats("method-stats", cl::desc("Print class count, the time per pipeline stage and the largest methods to stderr"));
static cl::opt<std::string> emit("emit", cl::desc("jar | classes | eco-mlir (after the eco rewrites) | jvm-mlir | jvm-stack-mlir"), cl::init("jar"));

static cl::opt<unsigned> literal_split_bytes("literal-split-bytes", cl::Hidden,
                                             cl::desc("Split a class's literal initialiser above this many bytes (tests)"),
                                             cl::init(0));

static cl::opt<unsigned> arm_budget(
    "arm-budget", cl::Hidden,
    cl::desc("Template-outlining budget in bytecode bytes (JVM_CGEN_014; default 8000, HotSpot's HugeMethodLimit; 0: off)"),
    cl::init(8000));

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
