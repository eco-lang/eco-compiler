//===- eco-jvmc.cpp - Eco dialect to JVM bytecode ---------------------------===//
//
//   eco-jvmc <in.mlir> -o <out.jar> [--classes-dir d] [--main-class Name]
//            [--emit-map f] [--class-path cp] [--bundle-runtime eco-runtime.jar]
//            [--method-stats]
//
// Parses an eco-dialect module (bytecode or text) with the eco, func, arith
// and scf dialects, verifies it, lowers it to JVM classes
// (plans/jvm-backend-05-lowering.md) and writes a jar whose Main-Class starts
// the program on eco-runtime.jar; with --bundle-runtime the runtime's entries
// are copied into the jar, so `java -jar out.jar` runs it alone (E10). The
// work is EcoJvmDriver.h's lowerFileToJar, which `eco make --output=x.jar`
// also runs in process. Errors go to stderr as `eco-jvmc: <message>`, one per
// line, and the exit status is 1.
//
//===----------------------------------------------------------------------===//

#include "EcoJvmDriver.h"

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
static cl::opt<bool> stats("method-stats", cl::desc("Print class count and the largest methods to stderr"));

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
    job.method_stats = stats;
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
