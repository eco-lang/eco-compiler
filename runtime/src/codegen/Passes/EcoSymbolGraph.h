//===- EcoSymbolGraph.h - Symbol reference graph of an llvm-dialect module -===//
//
// Deciding which functions of an llvm-dialect module are used, called, or have
// their address taken needs to know which top-level symbols refer to which
// others, and how, in the form LLVM will see once the module is translated. This
// component computes that as a graph, with one set of rules for every user.
//
// The graph's nodes are the module's top-level symbol operations (those with a
// `sym_name`), in module order. An edge from node A to node B means that A, or an
// operation nested anywhere inside A, refers to B. Each edge carries a set of
// edge kinds, combined with `|` when A refers to B more than once:
//   - `Call`: B is called directly by an `llvm.call`.
//   - `CallMismatch`: B's address is the callee of an indirect `llvm.call` whose
//     function type differs from B's.
//   - `Address`: any other reference.
// The last two count as taking B's address. `CallMismatch` is among them because
// LLVM's `Function::hasAddressTaken()`, as called by default, does not accept a
// call with a different function type as a direct call.
//
// The kinds model the module after translation, which differs from the MLIR in
// how `llvm.mlir.addressof` turns out:
//   - An `addressof` with no uses becomes nothing in LLVM, so it adds no edge
//     unless `build` is asked to keep it.
//   - An `addressof @f` whose every use is the callee operand of an indirect
//     `llvm.call` is treated as a direct call: `Call` when every such call has
//     f's function type, `CallMismatch` when one does not.
//   - Any other used `addressof`, including one of a symbol that is not an
//     `llvm.func`, is `Address`.
// Any other symbol reference in an operation's attributes is `Call` when it is
// the `callee` of an `llvm.call`, and `Address` otherwise. Two places are not
// examined: the other inherent attributes of an `llvm.call`, and the other
// attributes of an `addressof`. An attribute that is itself a nested reference
// such as `@a::@b` counts as a reference to its root, `@a`. A nested reference
// inside another attribute, such as an array, also counts as a reference to
// `@b`. A reference to a name that is not a top-level symbol of the module adds
// no edge.
//
// Top-level operations that are not symbols can hold references too. Those
// belong to no node, so `Graph` lists their targets separately.
//
// A graph is a snapshot. It is not part of the IR, and later changes to the
// module do not update it.
//
//===----------------------------------------------------------------------===//
#ifndef ECO_SYMBOL_GRAPH_H
#define ECO_SYMBOL_GRAPH_H

#include <atomic>
#include "mlir/IR/BuiltinOps.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/StringMap.h"

#include <cstdint>
#include <vector>

namespace eco::symscan {
struct ProgramScan;
}

namespace eco::symgraph {

/// The ways one symbol can refer to another, as set out in the file comment.
///
/// The values are bit flags. An edge's kind is the `|` of every way its source
/// refers to its target, held in a `uint8_t`.
enum EdgeKind : uint8_t { Call = 1, CallMismatch = 2, Address = 4 };

/// The set of all edge kinds.
inline constexpr uint8_t AllEdgeKinds = Call | CallMismatch | Address;

/// Returns whether an edge whose kinds are `kind` takes its target's address,
/// that is, whether it includes `CallMismatch` or `Address`.
inline bool takesAddress(uint8_t kind) {
    return (kind & (CallMismatch | Address)) != 0;
}

/// One top-level symbol operation of a module.
struct Node {
    /// The operation, which the module owns. The pointer is valid until the
    /// operation is erased. `build` always sets it; it is null in a `Node` made
    /// without a module.
    mlir::Operation *op = nullptr;
    mlir::StringAttr name;
    /// `isFunc` is set for an `llvm.func` and `isGlobal` for an
    /// `llvm.mlir.global`; any other symbol operation has neither.
    ///
    /// `isDef` says whether a function has a body, or whether a global has an
    /// initial value or an initializer region. It is false for any other symbol.
    ///
    /// `interposable` says whether a function has `weak`, `linkonce`,
    /// `extern_weak` or `common` linkage, with which the linker may put a
    /// different definition in its place. It is false for anything but a function.
    ///
    /// `localGlobal` says whether a global has `private`, `internal` or
    /// `available_externally` linkage, with which its object defines no symbol
    /// for other objects. It is false for anything but a global.
    bool isFunc = false, isGlobal = false, isDef = false,
         interposable = false, localGlobal = false;
};

/// The symbol references of one module at the time the graph was built, as set
/// out in the file comment.
///
/// `build` makes one. A node is identified by its index in `nodes`. The rules
/// stated on the members are what `build` produces; the members are public, and
/// nothing enforces the rules. A graph does not own the operations its nodes
/// point to, and does not follow changes to the module.
struct Graph {
    std::vector<Node> nodes; ///< In module order.
    /// Maps each node's name to its index in `nodes`.
    llvm::DenseMap<mlir::StringAttr, uint32_t> index;
    /// The edges, in compressed sparse row form. The targets of node `i` are
    /// `outTarget[j]` for `outBegin[i] <= j < outBegin[i + 1]`, in ascending
    /// order with no target twice. `outKind` holds each edge's kinds at the same
    /// position. `outBegin` has one more entry than `nodes`, except that it is
    /// empty in a graph whose `build` found `cancel` set.
    std::vector<uint32_t> outBegin, outTarget;
    std::vector<uint8_t> outKind;
    /// Targets of the references held by top-level operations that are not
    /// symbols. A target appears once per operation that refers to it.
    std::vector<uint32_t> extraRoots;
    /// The entries of `extraRoots` whose operation takes the target's address.
    std::vector<uint32_t> extraTakes;

    /// Returns the index of the node named `s`, or -1 if no top-level symbol
    /// has that name.
    int lookup(mlir::StringAttr s) const {
        auto it = index.find(s);
        return it == index.end() ? -1 : (int)it->second;
    }
};

/// Builds the symbol reference graph of `module`, which must not be changed
/// while this runs. The IR is read and not modified.
///
/// With `keepUnusedAddressOf`, an `llvm.mlir.addressof` with no uses still adds
/// an `Address` edge, so the graph also covers symbols that the MLIR names but
/// the translated module will not use.
///
/// The edges of the symbol nodes may be collected in parallel on the thread pool
/// of the module's context. With `serial`, all the work is done on the calling
/// thread.
///
/// `cancel` may be null. Otherwise it is read before each symbol's edges are
/// collected and once after the last. Once set, it must stay set until `build`
/// returns. If it is found set, the graph returned is incomplete, with an empty
/// `outBegin`, and must be dropped.
///
/// When the environment variable `ECO_SYMREF_VALIDATE` is set to a value that is
/// not empty and does not start with `0`, each node's edges are collected a
/// second time through `getAttrDictionary()`. The first node whose edges differ
/// is reported on standard error and the process aborts. The variable is read
/// once per process.
Graph build(mlir::ModuleOp module, bool keepUnusedAddressOf = false,
            bool serial = false, const std::atomic<bool> *cancel = nullptr);

/// Builds the same graph from `scan`, which must be of `module`, without
/// looking into its functions. Symbols may have been erased from the module
/// since the scan, and operations without references may have been added. With
/// `serial`, all the work is done on the calling thread.
Graph build(mlir::ModuleOp module, const symscan::ProgramScan &scan,
            bool keepUnusedAddressOf = false, bool serial = false);

/// Calls `fn(ref, isCallee)` for the symbol references held in `op`'s own
/// attributes, inherent and discardable, but not in the operations nested
/// inside it. `isCallee` is true only for the `callee` of an `llvm.call`.
/// The number of calls need not be the number of times a symbol is referred to.
///
/// The other inherent attributes of an `llvm.call` are not examined, so a
/// reference in one of them is missed. For an attribute that is itself a nested
/// reference such as `@a::@b`, `fn` is called once, with the whole reference.
/// For one inside another attribute, such as an array, it is also called with
/// `@b`.
///
/// Unlike a walk of `op->getAttrDictionary()`, this builds no `DictionaryAttr`
/// for an op whose inherent attributes are stored as properties. `fn` is not
/// kept after the call.
void forEachSymbolRef(mlir::Operation *op,
                      llvm::function_ref<void(mlir::SymbolRefAttr, bool)> fn);

/// Returns, for each top-level function that `module` defines, keyed by name,
/// whether its address is taken: whether an edge into it in `build(module)`, or a
/// reference to it from a top-level operation that is not a symbol, includes
/// `CallMismatch` or `Address`. This approximates what LLVM's
/// `Function::hasAddressTaken()` returns after translation. It can be true where
/// LLVM's answer is false, as for a function used only as the callee of an
/// `llvm.invoke`. Functions that are only declared are left out.
llvm::StringMap<bool> addressTakenByName(mlir::ModuleOp module);

} // namespace eco::symgraph

#endif // ECO_SYMBOL_GRAPH_H
