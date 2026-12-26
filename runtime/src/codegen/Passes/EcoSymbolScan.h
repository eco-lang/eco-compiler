//===- EcoSymbolScan.h - What the whole-program passes read of a symbol ----===//
//
// The passes and analyses that look at a whole lowered program (reachability, capacity hoisting, GC-free propagation,
// the unit plan and the split facts) need little of a function's body: which symbols it refers to and how, and its calls
// in order. `scanSymbol` collects all of that in one walk.
//
// A scan depends only on the symbol's own operation and on the types of the functions that it names. It holds nothing
// that those passes change, that is, no linkage and no passthrough attribute, so it stays valid while they run. It also
// points to no operation, only to names that the context owns, so it can be kept with the lowered code of a program's
// fragment.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYMBOL_SCAN_H
#define ECO_SYMBOL_SCAN_H

#include "mlir/IR/BuiltinAttributes.h"
#include "mlir/IR/BuiltinOps.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLFunctionalExtras.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace eco {
class DeferredBodies;
}

namespace eco::bytes {
class Writer;
class Reader;
}

namespace eco::symscan {

/// The ways in which an operation refers to a symbol, as bits. The first three are those of `symgraph::EdgeKind` and have
/// the same values.
enum RefBits : uint8_t {
    RefKinds = 0x07,  ///< The mask of the bits of `symgraph::EdgeKind`.
    RefUnused = 0x40, ///< By an `llvm.mlir.addressof` without uses. Such a reference sets none of `RefKinds`.
    RefNamed = 0x80,  ///< In any way but as the callee of a direct call.
};

/// The symbols that one symbol refers to by one name.
struct Ref {
    uint32_t name;    ///< An index in `SymbolScan::names`.
    uint8_t bits;     ///< The `RefBits` of all its references to that name.
    bool operator==(const Ref &o) const { return name == o.name && bits == o.bits; }
};

/// Facts about one call, as bits.
enum CallBits : uint8_t {
    CallHasCallee = 0x01,  ///< The call names its callee itself.
    CallDirect = 0x02,     ///< It does, or it goes through the address of a function whose type is the call's.
    CallInLoop = 0x04,     ///< Its block lies on a cycle that can be reached from the entry.
    CallCertain = 0x08,    ///< It is certain to run with the function, as EcoUnitPlan.h defines it.
};

/// One `llvm.call`.
struct Call {
    /// The name of the callee, or of the function whose address is called, as an index in `SymbolScan::names`.
    /// `kNoName` for any other indirect call.
    uint32_t name;
    uint8_t bits;     ///< Its `CallBits`.
    bool operator==(const Call &o) const { return name == o.name && bits == o.bits; }
};
constexpr uint32_t kNoName = UINT32_MAX;

/// What was read of one top-level operation. For anything but a function with a body only `names` and `refs` are set.
struct SymbolScan {
    bool defined = false;           ///< Whether it is a function with a body.
    std::vector<mlir::StringAttr> names; ///< The names that `refs` and `calls` use, each once, in order of first use.
    std::vector<Ref> refs;          ///< One for each name that `op` or an operation in it refers to.
    std::vector<Call> calls;        ///< In the order of a walk of the function.
    uint64_t ops = 0;               ///< One more than the number of operations, the function itself included.
    /// The number of operations that are not expected to fold into constants when translated to LLVM IR. Counted only for
    /// a function whose name ends in `$cap`; 0 for any other.
    uint64_t instructions = 0;
    /// The bytes of the `__eco_alloc_inline` calls outside loops whose size is a constant.
    uint64_t ownBytes = 0;
    bool inlineAsm = false;         ///< Whether it has inline assembly.
    bool otherCalls = false;        ///< Whether it has an invoke, a landing pad, or a call that is not an `llvm.call`.
    std::string abiReason;          ///< Why it cannot be called through the lazy resolver, or empty.
};

/// Scans `op`, a top-level operation of a lowered module.
///
/// `functionNamed` returns the `llvm.func` with a given name, or null. Only its type is read. The IR must not change
/// meanwhile, and scans of different operations can run at the same time if `functionNamed` allows it.
SymbolScan scanSymbol(mlir::Operation *op, llvm::function_ref<mlir::Operation *(mlir::StringAttr)> functionNamed);

/// The scans of all the top-level operations of a module.
///
/// The passes of one run share an object of this type, which the first of them that needs it fills. A symbol that has been
/// erased since keeps its scan here, and names in the other scans may refer to it.
struct ProgramScan {
    bool made = false; ///< Whether the module has been scanned.
    /// By symbol name. If two operations have the same name, that of the last one.
    llvm::DenseMap<mlir::StringAttr, SymbolScan> symbols;
    /// Of the operations that are not symbols, in module order.
    std::vector<SymbolScan> others;
    /// The functions of the program whose bodies have not been read, or null if all have. While it is set, only the scans
    /// tell which functions are defined, and a function must be completed before its body is looked at.
    std::shared_ptr<DeferredBodies> bodies;

    /// Returns the scan of the symbol `name`, or null if there is none.
    const SymbolScan *find(mlir::StringAttr name) const {
        auto it = symbols.find(name);
        return it == symbols.end() ? nullptr : &it->second;
    }
    /// Returns whether the function `name`, which must have been scanned, has a body.
    bool defines(mlir::StringAttr name) const { return find(name)->defined; }
};

/// Scans every top-level operation of `module`, on the thread pool of its context unless `serial` is set.
///
/// `cancel` may be null. Otherwise it is read before each operation, and once it is set, which must be for good, the
/// result is incomplete and must be dropped.
ProgramScan scanProgram(mlir::ModuleOp module, bool serial = false, const std::atomic<bool> *cancel = nullptr);

/// Adds to `scan` the scans of the operations of `module` that it does not have: the symbols without an entry, and all
/// operations that are not symbols. It then counts as made.
void completeScan(mlir::ModuleOp module, ProgramScan &scan);

/// Writes the scans of the symbols in `scan` to `w`, in an order that depends only on them. `ProgramScan::others` is left
/// out.
void encodeScan(const ProgramScan &scan, bytes::Writer &w);

/// Reads what `encodeScan` wrote into `scan`, with the names made in `context`. If the bytes are not valid, `r` is no longer
/// `ok` and the contents of `scan` have no meaning.
void decodeScan(bytes::Reader &r, mlir::MLIRContext *context, ProgramScan &scan);

/// Returns `shared` if it is not null, and otherwise `own`, after filling it from `module` if it has not been made.
const ProgramScan &scanOnce(mlir::ModuleOp module, ProgramScan *shared, ProgramScan &own);

} // namespace eco::symscan

#endif // ECO_SYMBOL_SCAN_H
