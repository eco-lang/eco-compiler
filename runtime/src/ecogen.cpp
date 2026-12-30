//===- ecogen.cpp - Eco dialect parse-and-verify tool ---------------------===//
//
// A command-line tool that checks whether a program is valid MLIR in the `eco`
// dialect, and shows it as text, without lowering it. Despite its name it
// generates no code: it runs no pass, and links neither the passes nor a back
// end.
//
// The input has one of the forms that `eco::loadProgramModule` reads: one MLIR
// module, as text or bytecode, or a bundle, which holds one program as several
// bytecode modules. The loader also verifies the module, so an invalid one is
// reported as a failure to parse, after MLIR's own message saying what is
// wrong.
//
// Only the `eco`, `func` and `builtin` dialects are loaded. An operation of
// another dialect, such as `arith`, is held only to the rules MLIR has for
// every operation, not to those of its own dialect. In a text input it must be
// written in MLIR's generic form, `"arith.addi"(%a, %b) : ...`, because its own
// syntax is not known here. A bytecode input of version 5 or later that holds
// such an operation may fail to load, or be read wrongly; the compiler's own
// files have an earlier version. An unknown operation of a loaded dialect, such
// as a misspelt `eco` one, is an error.
//
// Usage: ecogen <input.mlir> [-o <file>] [--verify-only] [--mlir-print-debuginfo]
//
// On success the line "Verification successful!" goes to standard output, and
// then, without `--verify-only`, the module is printed. With the default output
// both are in the same stream, which is therefore not valid MLIR as a whole; use
// `-o` to get the module alone.
//
// The exit status is 0 on success, and 1 if the command line is wrong, the input
// cannot be read, parsed or verified, or the output cannot be written.
//
//===----------------------------------------------------------------------===//

#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/OwningOpRef.h"
#include "mlir/Parser/Parser.h"
#include "mlir/Support/FileUtilities.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"

#include "llvm/Support/CommandLine.h"
#include "llvm/Support/InitLLVM.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/ToolOutputFile.h"
#include "llvm/Support/raw_ostream.h"

#include "codegen/dialect/EcoDialect.h"
#include "codegen/dialect/EcoOps.h"
#include "codegen/EcoProgramModule.h"

using namespace mlir;

namespace {
/// The path of the file to read, or `-` for standard input.
static llvm::cl::opt<std::string> inputFilename(
    llvm::cl::Positional,
    llvm::cl::desc("<input .mlir file>"),
    llvm::cl::Required);

/// The path of the file the module is printed to, or `-` for standard output. An
/// existing file is replaced. Not used with `--verify-only`.
static llvm::cl::opt<std::string> outputFilename(
    "o",
    llvm::cl::desc("Output filename (default: stdout)"),
    llvm::cl::value_desc("filename"),
    llvm::cl::init("-"));

/// Whether to stop once the module is verified, without printing it. The line that
/// reports success is still written.
static llvm::cl::opt<bool> verifyOnly(
    "verify-only",
    llvm::cl::desc("Only verify the input, don't print output"),
    llvm::cl::init(false));

/// Whether the printed module includes the source locations of its operations.
static llvm::cl::opt<bool> printDebugInfo(
    "mlir-print-debuginfo",
    llvm::cl::desc("Print debug info in MLIR output"),
    llvm::cl::init(false));

} // namespace

/// Loads the program in the main buffer of `sourceMgr` as one module and verifies
/// it, as `eco::loadProgramModule` does. If that fails, writes an error line to
/// standard error, after MLIR's own diagnostics, and returns null.
///
/// The module must not outlive `context`.
static OwningOpRef<ModuleOp> loadMLIR(MLIRContext &context,
                                       llvm::SourceMgr &sourceMgr) {
  auto module = eco::loadProgramModule(sourceMgr, &context);
  if (!module) {
    llvm::errs() << "Error: Failed to parse MLIR file\n";
    return nullptr;
  }
  return module;
}

/// Loads, verifies and prints the module that the command line names, and returns
/// the exit status. The file comment gives the options, the output and the status.
int main(int argc, char **argv) {
  llvm::InitLLVM initLLVM(argc, argv);

  llvm::cl::ParseCommandLineOptions(argc, argv,
      "Eco dialect code generation tool\n\n"
      "This tool parses MLIR files containing the Eco dialect,\n"
      "verifies them, and prints the output.\n");

  MLIRContext context;
  context.getOrLoadDialect<eco::EcoDialect>();
  context.getOrLoadDialect<func::FuncDialect>();

  // Otherwise an operation of a dialect not loaded above would be an error, and
  // programs also use dialects such as `arith`.
  context.allowUnregisteredDialects();

  std::string errorMessage;
  auto inputFile = openInputFile(inputFilename, &errorMessage);
  if (!inputFile) {
    llvm::errs() << "Error: " << errorMessage << "\n";
    return 1;
  }

  llvm::SourceMgr sourceMgr;
  sourceMgr.AddNewSourceBuffer(std::move(inputFile), llvm::SMLoc());

  auto module = loadMLIR(context, sourceMgr);
  if (!module) {
    return 1;
  }

  // This repeats the module op's own check. The load has already verified the
  // module and the operations inside it.
  if (failed(module->verify())) {
    llvm::errs() << "Error: Module verification failed\n";
    return 1;
  }

  llvm::outs() << "Verification successful!\n";

  if (verifyOnly) {
    return 0;
  }

  auto outputFile = openOutputFile(outputFilename, &errorMessage);
  if (!outputFile) {
    llvm::errs() << "Error: " << errorMessage << "\n";
    return 1;
  }

  OpPrintingFlags printFlags;
  if (printDebugInfo) {
    printFlags.enableDebugInfo();
  }

  module->print(outputFile->os(), printFlags);
  outputFile->os() << "\n";

  outputFile->keep();

  return 0;
}
