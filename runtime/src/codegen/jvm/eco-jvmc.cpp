//===- eco-jvmc.cpp - Eco dialect to JVM bytecode ---------------------------===//
//
//   eco-jvmc <in.mlir> -o <out.jar> [--classes-dir d] [--main-class Name]
//            [--emit-map f] [--class-path cp] [--method-stats]
//
// Parses an eco-dialect module (bytecode or text) with the eco, func, arith
// and scf dialects, verifies it, lowers it to JVM classes
// (plans/jvm-backend-05-lowering.md) and writes a jar whose Main-Class starts
// the program on eco-runtime.jar. Errors go to stderr as
// `eco-jvmc: <message>`, one per line, and the exit status is 1.
//
//===----------------------------------------------------------------------===//

#include "JarWriter.h"
#include "JvmLowering.h"

#include "EcoDialect.h"
#include "EcoOps.h"

#include "mlir/Dialect/Arith/IR/Arith.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/Dialect/SCF/IR/SCF.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/OwningOpRef.h"
#include "mlir/IR/Verifier.h"
#include "mlir/Parser/Parser.h"
#include "mlir/Support/FileUtilities.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/InitLLVM.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>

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
static cl::opt<bool> stats("method-stats", cl::desc("Print class count and the largest methods to stderr"));

static int report(const std::string &msg) {
    llvm::errs() << "eco-jvmc: " << msg << "\n";
    return 1;
}

int main(int argc, char **argv) {
    llvm::InitLLVM init_llvm(argc, argv);
    cl::ParseCommandLineOptions(argc, argv, "Eco dialect to JVM bytecode\n");

    mlir::MLIRContext context;
    context.getOrLoadDialect<eco::EcoDialect>();
    context.getOrLoadDialect<mlir::func::FuncDialect>();
    context.getOrLoadDialect<mlir::arith::ArithDialect>();
    context.getOrLoadDialect<mlir::scf::SCFDialect>();

    std::string err;
    auto file = mlir::openInputFile(input_file, &err);
    if (!file) {
        return report(err);
    }
    llvm::SourceMgr source_mgr;
    source_mgr.AddNewSourceBuffer(std::move(file), llvm::SMLoc());
    // Parse diagnostics go to stderr through the default handler.
    mlir::ParserConfig config(&context, /*verifyAfterParse=*/true);
    mlir::OwningOpRef<mlir::ModuleOp> module = mlir::parseSourceFile<mlir::ModuleOp>(source_mgr, config);
    if (!module) {
        return report("failed to parse " + input_file);
    }

    std::string mc = main_class;
    std::replace(mc.begin(), mc.end(), '.', '/');
    eco::jvm::JvmLowerOptions opts;
    opts.main_class = mc;
    eco::jvm::JvmProgram prog;
    std::vector<std::string> errors;
    bool ok = eco::jvm::lowerModule(*module, opts, prog, errors);
    for (const std::string &w : prog.warnings) {
        llvm::errs() << "eco-jvmc: warning: " << w << "\n";
    }
    if (!ok) {
        for (const std::string &e : errors) {
            report(e);
        }
        if (errors.empty()) {
            report("lowering failed");
        }
        return 1;
    }

    if (stats) {
        std::vector<eco::jvm::MethodSize> m = prog.methods;
        std::stable_sort(m.begin(), m.end(), [](auto &a, auto &b) { return a.code_length > b.code_length; });
        llvm::errs() << "eco-jvmc: " << prog.classes.size() << " classes, " << prog.methods.size() << " functions\n";
        for (size_t i = 0; i < m.size() && i < 5; ++i) {
            llvm::errs() << "eco-jvmc: method " << m[i].method << " (@" << m[i].function << "): " << m[i].code_length
                         << " bytes\n";
        }
    }

    eco::jvm::JarWriter jar;
    jar.setMainClass(mc);
    if (!class_path.empty()) {
        jar.setClassPath(class_path);
    }
    for (auto &[name, bytes] : prog.classes) {
        if (eco::jvm::Status s = jar.addClass(name, bytes); !s) {
            return report(s.error().message);
        }
    }
    if (!emit_map.empty()) {
        std::vector<eco::jvm::u8> bytes(prog.symbol_map.begin(), prog.symbol_map.end());
        if (eco::jvm::Status s = eco::jvm::writeFileAtomically(emit_map, bytes); !s) {
            return report(s.error().message);
        }
    }
    if (!classes_dir.empty()) {
        if (eco::jvm::Status s = jar.writeToDirectory(classes_dir); !s) {
            return report(s.error().message);
        }
    }
    if (!output_file.empty()) {
        if (eco::jvm::Status s = jar.writeFile(output_file); !s) {
            return report(s.error().message);
        }
    } else if (classes_dir.empty()) {
        return report("no output: give -o <out.jar> or --classes-dir <dir>");
    }
    return 0;
}
