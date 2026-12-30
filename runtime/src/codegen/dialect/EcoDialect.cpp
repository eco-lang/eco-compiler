#include "EcoDialect.h"
#include "EcoOps.h"

#include "mlir/IR/DialectImplementation.h"
#include "llvm/ADT/TypeSwitch.h"

using namespace mlir;
using namespace eco;

#include "eco/EcoDialect.cpp.inc"

// The type definitions must come before `EcoDialect::initialize`: `addTypes` needs each type's storage class to be
// complete, and for a type with parameters the header only declares that class.
#define GET_TYPEDEF_CLASSES
#include "eco/EcoTypes.cpp.inc"

//===----------------------------------------------------------------------===//
// Dialect Initialization
//===----------------------------------------------------------------------===//

/// Registers every type and operation that TableGen generated for the dialect. The generated constructor calls it.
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

/// Checks `eco.flags_type`, a discardable attribute that names the type of the flags a program takes from its host. Any
/// other attribute passes. The native back end reads it from `@main`, but this check accepts it on any operation.
///
/// The value may be an integer or a symbol. An integer is a type id, either an index into the program's
/// `eco.type_table` or a stable type key, or else `kNoFlagsType` from `EcoTypeKeys.h` for a program without flags.
/// It is accepted whatever its value, so an id that names no type is not caught here. A symbol must name an
/// `eco.type_desc`, the operation that describes one type, in the nearest symbol table, which is `op` itself if `op`
/// is one. A symbol that does not, or a value of any other kind, is reported as an error at `op` and fails the check.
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
