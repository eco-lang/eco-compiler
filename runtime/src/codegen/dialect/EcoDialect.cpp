//===- EcoDialect.cpp - Eco dialect implementation ------------------------===//
//
// Compiles the TableGen-generated dialect and type definitions, and registers
// the generated types and operations when the dialect is loaded.
//
//===----------------------------------------------------------------------===//

#include "EcoDialect.h"
#include "EcoOps.h"

#include "mlir/IR/DialectImplementation.h"
#include "llvm/ADT/TypeSwitch.h"

using namespace mlir;
using namespace eco;

#include "eco/EcoDialect.cpp.inc"

// Pull in the generated TypeStorage class definitions, getters, and
// parse/print methods. These must be complete in this TU because
// EcoDialect::initialize() below calls addTypes<>, which instantiates
// templates that require TypeStorage types to be complete.
#define GET_TYPEDEF_CLASSES
#include "eco/EcoTypes.cpp.inc"

//===----------------------------------------------------------------------===//
// Dialect Initialization
//===----------------------------------------------------------------------===//

// Registers every type and operation that TableGen generated for the dialect.
// MLIR calls this once, when the dialect is loaded into a context.
void EcoDialect::initialize() {
  addTypes<
#define GET_TYPEDEF_LIST
#include "eco/EcoTypes.cpp.inc"
      >();

  addOperations<
#define GET_OP_LIST
#include "eco/EcoOps.cpp.inc"
      >();
}

//===----------------------------------------------------------------------===//
// Discardable attributes
//===----------------------------------------------------------------------===//

// Checks the discardable `eco.*` attributes the dialect gives a meaning to; any other passes.
//
// `eco.flags_type` (on `@main`, CGEN_101): an integer type id (a key or a rank, or 0xFFFFFFFF for no flags), or
// with type descriptors a symbol naming an `eco.type_desc` (CGEN_109).
LogicalResult EcoDialect::verifyOperationAttribute(Operation *op, NamedAttribute attr) {
  if (attr.getName().getValue() != "eco.flags_type")
    return success();
  if (isa<IntegerAttr>(attr.getValue()))
    return success();
  auto sym = dyn_cast<FlatSymbolRefAttr>(attr.getValue());
  if (!sym)
    return op->emitOpError("eco.flags_type must be an integer type id or a symbol naming an eco.type_desc");
  Operation *target = SymbolTable::lookupNearestSymbolFrom(op, sym.getAttr());
  if (!target || !isa<TypeDescOp>(target))
    return op->emitOpError("eco.flags_type '") << sym.getValue() << "' does not name an eco.type_desc";
  return success();
}
