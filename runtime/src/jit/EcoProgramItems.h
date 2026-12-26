//===- EcoProgramItems.h - The module and externs items of a program set --===//
//
// Before eco-run can run a program it parses it and runs the whole-program MLIR passes over it. Its program cache keeps
// the results of that work so that a later run of the same program can skip it. The results are kept as items, each a
// string of bytes, and this component converts two of the items to bytes and back.
//
// The first is the module item. It holds the frozen module, which is the program's MLIR after the passes and then
// `prepareSplitSource`, in EcoSplit.h, have changed it. The module is not changed again after that, and the code of the
// program is lowered from copies of parts of it. The second is the externs item. It holds the external names, which are
// roughly the symbols that the program uses but does not define, so that they can be checked against the JIT's symbol
// table without walking the module for them. `externalDeclarationNames`, in EcoJIT.h, has the exact rule.
//
// A module that is read back has to lower to the same code as the module that was written. MLIR's bytecode alone does
// not ensure that. Most attributes are equal when their contents are, but the alias scopes, alias scope domains and
// access groups of the LLVM dialect can be told apart by an identity as well, and two scopes of one domain must still
// be in one domain after reading. The bytecode written here has its own encoding for these three, so
// `readProgramModule` must be used to read it.
//
// Reading a module does not verify it, and there is no checksum in either item. A caller that reads bytes from a file
// must make sure by other means that they are the bytes that were written. Nothing here reads a file or an environment
// variable.
//
// The unit plan and the split facts, two other items, are encoded beside their types, by `encodeUnitPlan` in
// EcoUnitPlan.h and `encodeSplitFacts` in EcoSplit.h.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_PROGRAM_ITEMS_H
#define ECO_PROGRAM_ITEMS_H

#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/OwningOpRef.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/MemoryBufferRef.h"
#include "llvm/Support/raw_ostream.h"

#include <string>
#include <vector>

namespace eco::symscan {
struct ProgramScan;
}

namespace eco {
// EcoJIT.h declares this function too, with its documentation and the default argument. It is repeated here so that
// code that does not use the engine can call it without that header.
std::vector<std::string> externalDeclarationNames(mlir::Operation *module, bool parallel,
                                                  const symscan::ProgramScan *scan);
} // namespace eco

namespace eco::jit {

/// The name of the producer that is recorded in the module item's bytecode. It is fixed, where MLIR's default would
/// contain the LLVM version, so that the producer does not make the bytes differ.
inline constexpr const char *kProgramModuleProducer = "eco-run-program-module";

/// The encodings in which a module can be written. `readProgramModule` accepts each of them without being told which.
///
/// `Bytecode` is MLIR's bytecode. `Text` is MLIR text in which an operation may use its dialect's own syntax, and
/// `GenericText` is MLIR text in which every operation has the generic syntax.
enum class ProgramModuleFormat { Bytecode, Text, GenericText };

/// Writes `module` to `os` in `format`, with the source locations of its operations.
///
/// The module must be valid, because it is not verified first, and must not change during the call. Returns an error if
/// MLIR's bytecode writer fails. Writing text never returns an error. In neither case is `os` checked for errors.
llvm::Error writeProgramModule(mlir::ModuleOp module, llvm::raw_ostream &os,
                               ProgramModuleFormat format = ProgramModuleFormat::Bytecode);

/// Reads a module that `writeProgramModule` wrote, in any format, and creates it in `context`, which must outlive it.
///
/// The context must have eco's dialects loaded and must allow unregistered operations, because the frozen module can
/// hold operations of one unregistered kind, `eco.mcall`, each of which calls a declared function. Reading does not
/// need the LLVM translations that `registerSplitTranslations`, in EcoSplit.h, registers for lowering.
///
/// Returns an error if the bytes cannot be decoded or hold anything but one module. The module is not verified, so
/// bytes that decode to an invalid module are not noticed. Diagnostics that MLIR's bytecode reader emits reach the
/// handlers of `context`. Those of its text parser are discarded.
llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>> readProgramModule(llvm::MemoryBufferRef bytes,
                                                                   mlir::MLIRContext &context);

/// Encodes the external names of a program, as `externalDeclarationNames` returns them.
///
/// The names must be non-empty and in strictly ascending order. That is not checked here, but `decodeExternNames`
/// refuses the bytes of any other list.
std::string encodeExternNames(const std::vector<std::string> &names);
/// Decodes names encoded by `encodeExternNames`.
///
/// Returns an error if the bytes are cut short, malformed or followed by others, if a name is empty, or if the names
/// are not in strictly ascending order.
llvm::Expected<std::vector<std::string>> decodeExternNames(llvm::StringRef bytes);

} // namespace eco::jit

#endif // ECO_PROGRAM_ITEMS_H
