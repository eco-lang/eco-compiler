//===- EcoProgramItems.h - The module and externs items of a program set --===//
//
// Two of the items eco-run's program cache stores per program key
// (plans/eco-run-tiering-12-lazy-cached-startup.md A2; EcoProgramCache.h): the frozen module, as
// MLIR bytecode, and the external names the up-front check reads. The plan and the split facts
// have their codecs beside their types (`encodeUnitPlan` in EcoUnitPlan.h, `encodeSplitFacts` in
// EcoSplit.h). No codec here reads an environment variable or a file.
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

namespace eco {
// Declared in EcoJIT.h too (its documentation and the default argument are there); defined in
// EcoProgramItems.cpp.
std::vector<std::string> externalDeclarationNames(mlir::Operation *module, bool parallel);
} // namespace eco

namespace eco::jit {

// The producer string of the module item's bytecode (fixed, so the bytes depend on the module
// only).
inline constexpr const char *kProgramModuleProducer = "eco-run-program-module";

// The module item's encodings: MLIR bytecode, or MLIR text with locations (custom or generic
// form).
enum class ProgramModuleFormat { Bytecode, Text, GenericText };

// Writes `module` (frozen: after the pipeline and compact calls) to `os` in `format`, with
// locations. Fails only when MLIR's writer does.
llvm::Error writeProgramModule(mlir::ModuleOp module, llvm::raw_ostream &os,
                               ProgramModuleFormat format = ProgramModuleFormat::Bytecode);

// Reads a module item into `context`, which must have the eco dialects loaded, unregistered
// operations allowed (`eco.mcall`) and the split translations registered
// (`registerSplitTranslations`), as the loader's context has. Either encoding (bytecode is
// recognised by its magic). Not verified (the bytes are those of a verified module, under the
// payload digest). Fails on bytes that are not such a module.
llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>> readProgramModule(llvm::MemoryBufferRef bytes,
                                                                   mlir::MLIRContext &context);

// The externs item: `externalDeclarationNames`'s names (sorted, distinct).
std::string encodeExternNames(const std::vector<std::string> &names);
// Fails on malformed bytes, an empty name, or names not strictly ascending.
llvm::Expected<std::vector<std::string>> decodeExternNames(llvm::StringRef bytes);

} // namespace eco::jit

#endif // ECO_PROGRAM_ITEMS_H
