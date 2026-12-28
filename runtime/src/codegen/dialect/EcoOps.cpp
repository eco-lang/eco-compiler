// The hand-written parts of the Eco ops declared in `Ops.td`.
//
// The op classes are generated, and their declarations are in generated code, so each member function defined here
// carries its comment at its definition.

#include "EcoOps.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
#include "EcoDialect.h"
#include "../../allocator/Heap.hpp"  // NULL_CONS_MAX and the field and arity limits

#include "mlir/IR/OpImplementation.h"
#include "mlir/IR/Builders.h"
#include "mlir/IR/BuiltinTypes.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/Interfaces/SideEffectInterfaces.h"
#include "mlir/Interfaces/ControlFlowInterfaces.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"

using namespace mlir;
using namespace eco;

//===----------------------------------------------------------------------===//
// SymbolUserOpInterface: verifySymbolUses
//===----------------------------------------------------------------------===//

/// Checks that `sym` names a symbol visible from `op`. If it does not, reports an error on `op` that calls the symbol
/// a `desc`. A null `sym` passes.
static LogicalResult verifySymRef(Operation *op, FlatSymbolRefAttr sym,
                                  SymbolTableCollection &symbolTable,
                                  StringRef desc) {
  if (!sym) return success();
  if (!symbolTable.lookupNearestSymbolFrom(op, sym))
    return op->emitOpError("references undefined ") << desc << " '" << sym.getValue() << "'";
  return success();
}

/// Checks that the operand of an `eco.hash.mix` has the type its `kind` names: `i64` for `int`, `f64` for `float`,
/// `i32` for `char`, `i1` for `bool`, and `!eco.value` for `string`, `boolword` and `hashed`. The kind `marker` needs
/// a `marker` attribute instead, and its operand's type is not checked. Any other kind is rejected.
LogicalResult HashMixOp::verify() {
    Type t = getValue().getType();
    llvm::StringRef kind = getKind();
    if (kind == "marker") {
        if (!getMarker()) return emitOpError("kind 'marker' needs a marker attribute");
        return success();
    }
    bool ok = (kind == "int" && t.isInteger(64)) || (kind == "float" && t.isF64()) ||
              (kind == "char" && t.isInteger(32)) || (kind == "bool" && t.isInteger(1)) ||
              ((kind == "string" || kind == "boolword" || kind == "hashed") && isa<ValueType>(t));
    if (!ok)
        return emitOpError("operand type ") << t << " does not match kind '" << kind << "'";
    return success();
}

/// Checks that the operand of an `eco.hash` has the type its `kind` names: `i64` for `int`, `f64` for `float`, `i32`
/// for `char`, `i1` for `bool`, and `!eco.value` for `string`, `value` and `hashed`. Any other kind is rejected.
LogicalResult HashOp::verify() {
    Type t = getValue().getType();
    llvm::StringRef kind = getKind();
    bool ok = (kind == "int" && t.isInteger(64)) || (kind == "float" && t.isF64()) ||
              (kind == "char" && t.isInteger(32)) || (kind == "bool" && t.isInteger(1)) ||
              ((kind == "string" || kind == "value" || kind == "hashed") && isa<ValueType>(t));
    if (!ok)
        return emitOpError("operand type ") << t << " does not match kind '" << kind << "'";
    return success();
}

/// Checks a direct call's callee: it must name an existing symbol, and when that is a `func.func` the call's operand
/// and result types must equal its signature exactly. Any other symbol, such as an `llvm.func`, passes without a
/// comparison. An indirect call passes.
LogicalResult CallOp::verifySymbolUses(SymbolTableCollection &symbolTable) {
  auto callee = getCalleeAttr();
  if (!callee)
    return success();
  if (failed(verifySymRef(*this, callee, symbolTable, "function")))
    return failure();
  auto fn = symbolTable.lookupNearestSymbolFrom<func::FuncOp>(*this, callee);
  if (!fn)
    return success();
  FunctionType fnTy = fn.getFunctionType();
  auto operandTypes = getOperands().getTypes();
  if (fnTy.getNumInputs() != operandTypes.size())
    return emitOpError("passes ") << operandTypes.size()
           << " operands but callee '" << callee.getValue() << "' takes "
           << fnTy.getNumInputs();
  for (auto [i, pair] : llvm::enumerate(llvm::zip(operandTypes, fnTy.getInputs())))
    if (std::get<0>(pair) != std::get<1>(pair))
      return emitOpError("operand ") << i << " has type " << std::get<0>(pair)
             << " but callee '" << callee.getValue() << "' expects "
             << std::get<1>(pair);
  auto resultTypes = getResultTypes();
  if (fnTy.getNumResults() != resultTypes.size())
    return emitOpError("has ") << resultTypes.size()
           << " results but callee '" << callee.getValue() << "' returns "
           << fnTy.getNumResults();
  for (auto [i, pair] : llvm::enumerate(llvm::zip(resultTypes, fnTy.getResults())))
    if (std::get<0>(pair) != std::get<1>(pair))
      return emitOpError("result ") << i << " has type " << std::get<0>(pair)
             << " but callee '" << callee.getValue() << "' returns "
             << std::get<1>(pair);
  return success();
}

/// Checks that `function` names an existing symbol, and that one named `Elm_Kernel_*` is a `func.func`. The compiler
/// must emit a declaration for each kernel function that a closure is made of.
LogicalResult PapCreateOp::verifySymbolUses(SymbolTableCollection &symbolTable) {
  if (failed(verifySymRef(*this, getFunctionAttr(), symbolTable, "function")))
    return failure();
  auto funcName = getFunctionAttr().getValue();
  if (funcName.starts_with("Elm_Kernel_")) {
    if (!symbolTable.lookupNearestSymbolFrom<func::FuncOp>(*this, getFunctionAttr()))
      return emitOpError("kernel function '") << funcName
             << "' has no func.func declaration; compiler must emit one (CGEN_057)";
  }
  return success();
}

namespace {
/// Where a closure value came from: the `eco.papCreate` that made it, and how many of its evaluator's parameters are
/// already filled.
struct PapOrigin {
  FlatSymbolRefAttr function;
  int64_t arity = 0;
  /// The number of parameters filled: the captures, plus the arguments of every partial typed `eco.papExtend`
  /// between the creation and the value. Typed means that the extend has `remaining_arity`, and partial that it has
  /// fewer new arguments than that.
  size_t offset = 0;
};
/// The outcome of tracing a closure value back to its creation.
///
/// - `Unknown`: no single origin could be established.
/// - `Found`: the origin was filled in.
/// - `Cycle`: the value leads only to block arguments that the trace has already entered. It neither confirms nor
///   contradicts an origin found by another path.
enum class TraceResult { Unknown, Found, Cycle };
} // namespace

/// Traces `clo` back through partial typed `eco.papExtend`s and through block arguments to the `eco.papCreate` that
/// made it. Writes the creation and the number of filled parameters to `origin`, which is meaningful only when the
/// result is `Found`.
///
/// A block argument is `Found` when at least one incoming value is `Found`, the others are `Found` or `Cycle`, and
/// all that are found agree on the function, the arity and the offset. `visiting` collects the block arguments
/// entered so far, and must be empty on the first call.
static TraceResult traceClosureOrigin(Value clo, PapOrigin &origin,
                                      llvm::SmallPtrSetImpl<Value> &visiting);

/// Appends to `in` the values that `arg` can receive. For a parameter of a joinpoint's body they are the matching
/// operands of the `eco.jump`s that target the joinpoint, and otherwise the matching operands of the predecessors'
/// branches.
///
/// Returns false, with `in` possibly part filled, when there is no incoming value or one cannot be named. That
/// includes an argument of an entry block outside a joinpoint, which is a parameter of a function or region, and an
/// argument of any block of a joinpoint other than its body's entry block.
static bool collectIncoming(BlockArgument arg, SmallVectorImpl<Value> &in) {
  Block *block = arg.getOwner();
  unsigned idx = arg.getArgNumber();
  Operation *parent = block->getParentOp();
  if (auto jp = dyn_cast_or_null<JoinpointOp>(parent)) {
    if (block != &jp.getBody().front())
      return false;
    uint64_t id = jp.getId();
    bool ok = true;
    // A jump targets the nearest enclosing joinpoint with its id, which is
    // `jp` unless another joinpoint with the same id lies in between.
    auto visit = [&](JumpOp jump) {
      if (jump.getTarget() != id)
        return WalkResult::advance();
      for (Operation *p = jump->getParentOp(); p && p != jp.getOperation();
           p = p->getParentOp())
        if (auto inner = dyn_cast<JoinpointOp>(p))
          if (inner.getId() == id)
            return WalkResult::advance();
      if (idx >= jump.getArgs().size()) {
        ok = false;
        return WalkResult::interrupt();
      }
      in.push_back(jump.getArgs()[idx]);
      return WalkResult::advance();
    };
    jp.getBody().walk(visit);
    if (ok)
      jp.getContinuation().walk(visit);
    return ok && !in.empty();
  }
  if (block->isEntryBlock())
    return false;  // a function parameter or a region argument
  for (auto it = block->pred_begin(), e = block->pred_end(); it != e; ++it) {
    auto br = dyn_cast<BranchOpInterface>((*it)->getTerminator());
    if (!br)
      return false;
    Value v = br.getSuccessorOperands(it.getSuccessorIndex())[idx];
    if (!v)
      return false;  // produced by the terminator itself
    in.push_back(v);
  }
  return !in.empty();
}

static TraceResult traceClosureOrigin(Value clo, PapOrigin &origin,
                                      llvm::SmallPtrSetImpl<Value> &visiting) {
  if (Operation *def = clo.getDefiningOp()) {
    if (auto c = dyn_cast<PapCreateOp>(def)) {
      origin = {c.getFunctionAttr(), static_cast<int64_t>(c.getArity()),
                static_cast<size_t>(c.getNumCaptured())};
      return TraceResult::Found;
    }
    auto prev = dyn_cast<PapExtendOp>(def);
    if (!prev || !prev.getRemainingArityAttr())
      return TraceResult::Unknown;
    size_t prevReal = prev.getNewargs().size();
    if (static_cast<int64_t>(prevReal) >= prev.getRemainingArityAttr().getInt())
      return TraceResult::Unknown;  // not partial: the evaluator has run
    // A cycle through an extend adds newargs per round: unknown, not neutral.
    if (traceClosureOrigin(prev.getClosure(), origin, visiting) != TraceResult::Found)
      return TraceResult::Unknown;
    origin.offset += prevReal;
    return TraceResult::Found;
  }
  auto arg = cast<BlockArgument>(clo);
  if (!visiting.insert(clo).second)
    return TraceResult::Cycle;
  SmallVector<Value, 4> incoming;
  if (!collectIncoming(arg, incoming))
    return TraceResult::Unknown;
  bool found = false;
  for (Value v : incoming) {
    PapOrigin o;
    TraceResult r = traceClosureOrigin(v, o, visiting);
    if (r == TraceResult::Unknown)
      return TraceResult::Unknown;
    if (r == TraceResult::Cycle)
      continue;
    if (found && (o.function != origin.function || o.arity != origin.arity ||
                  o.offset != origin.offset))
      return TraceResult::Unknown;  // incoming values from different creations
    origin = o;
    found = true;
  }
  return found ? TraceResult::Found : TraceResult::Cycle;
}

/// Checks an `eco.papExtend` against the functions it names or reaches.
///
/// A `_fast_evaluator`, when present, must name an existing symbol. Nothing else is checked for a generic extend, one
/// without `remaining_arity`. In this function a typed extend is saturated when it has exactly `remaining_arity` new
/// arguments. For a typed extend with both a `_capture_abi` and a fast evaluator that is a `func.func`:
///
/// - the `_capture_abi` types must equal the evaluator's leading parameter types;
/// - on a saturated extend, the new arguments must equal the parameters after those, and the result type must equal
///   the evaluator's when the arguments complete its signature.
///
/// A typed extend is also compared with the function its closure was made of, when the closure traces to a single
/// origin and that function is a `func.func` with exactly `arity` parameters. The new arguments must equal the
/// parameters from the traced offset on (in both comparisons, new arguments beyond the last parameter are not
/// compared), and the result type must equal the function's when the extend is saturated and the arguments complete
/// the signature. A closure whose origin cannot be traced is not compared.
///
/// In both comparisons, the result type is compared only when the function has exactly one result.
LogicalResult PapExtendOp::verifySymbolUses(SymbolTableCollection &symbolTable) {
  if (auto fast = getOperation()->getAttrOfType<FlatSymbolRefAttr>("_fast_evaluator"))
    if (failed(verifySymRef(*this, fast, symbolTable, "fast evaluator")))
      return failure();

  // The lowering loads one capture per `_capture_abi` entry at that type and calls the fast evaluator with the
  // captures followed by the new arguments, so a mismatch here would read a capture at the wrong kind.
  if (getRemainingArityAttr()) {
    auto fast = getOperation()->getAttrOfType<FlatSymbolRefAttr>("_fast_evaluator");
    auto captureAbi = getOperation()->getAttrOfType<ArrayAttr>("_capture_abi");
    if (fast && captureAbi) {
      if (auto clone = symbolTable.lookupNearestSymbolFrom<func::FuncOp>(*this, fast)) {
        auto inputs = clone.getFunctionType().getInputs();
        if (captureAbi.size() > inputs.size())
          return emitOpError("CGEN_CLOSURE_005: _capture_abi has ")
                 << captureAbi.size() << " entries but fast evaluator '"
                 << fast.getValue() << "' has only " << inputs.size()
                 << " parameters";
        for (auto [i, attr] : llvm::enumerate(captureAbi)) {
          auto typeAttr = dyn_cast<TypeAttr>(attr);
          if (!typeAttr)
            return emitOpError("CGEN_CLOSURE_005: _capture_abi entry ")
                   << i << " is not a type: " << attr;
          if (typeAttr.getValue() != inputs[i])
            return emitOpError("CGEN_CLOSURE_005: _capture_abi entry ")
                   << i << " has type " << typeAttr.getValue()
                   << " but fast evaluator '" << fast.getValue()
                   << "' expects " << inputs[i] << " at parameter " << i;
        }
      }
    }
  }

  // The new arguments fill evaluator parameters, and a saturated extend may become a direct `eco.call` with these
  // operands, so their types must be the evaluator's parameter types.
  auto remainingArityAttr = getRemainingArityAttr();
  if (!remainingArityAttr)
    return success();
  auto newargs = getNewargs();
  const bool saturated =
      static_cast<int64_t>(newargs.size()) == remainingArityAttr.getInt();
  Type resultType = getResult().getType();

  auto checkAgainst = [&](func::FuncOp callee, StringRef role, size_t offset,
                          bool appliesAll) -> LogicalResult {
    auto inputs = callee.getFunctionType().getInputs();
    for (size_t i = 0; i < newargs.size() && offset + i < inputs.size(); ++i) {
      Type actual = newargs[i].getType();
      Type expected = inputs[offset + i];
      if (actual != expected)
        return emitOpError("CGEN_003: typed papExtend newarg ")
               << i << " has type " << actual << " but " << role << " '"
               << callee.getSymName() << "' expects " << expected
               << " at parameter " << (offset + i)
               << " (box/unbox the arg to the callee's param ABI)";
    }
    auto results = callee.getFunctionType().getResults();
    if (appliesAll && results.size() == 1 && results[0] != resultType)
      return emitOpError("CGEN_056: saturated typed papExtend result type ")
             << resultType << " does not match " << role << " '"
             << callee.getSymName() << "' result type " << results[0];
    return success();
  };

  auto fast = getOperation()->getAttrOfType<FlatSymbolRefAttr>("_fast_evaluator");
  auto captureAbi = getOperation()->getAttrOfType<ArrayAttr>("_capture_abi");
  if (saturated && fast && captureAbi) {
    if (auto clone = symbolTable.lookupNearestSymbolFrom<func::FuncOp>(*this, fast)) {
      size_t nInputs = clone.getFunctionType().getNumInputs();
      if (failed(checkAgainst(clone, "fast evaluator", captureAbi.size(),
                              captureAbi.size() + newargs.size() == nInputs)))
        return failure();
    }
  }

  PapOrigin origin;
  llvm::SmallPtrSet<Value, 8> visiting;
  if (traceClosureOrigin(getClosure(), origin, visiting) != TraceResult::Found)
    return success();
  // The evaluator takes the captures followed by the remaining parameters.
  auto callee = symbolTable.lookupNearestSymbolFrom<func::FuncOp>(*this, origin.function);
  if (!callee)
    return success();
  size_t nInputs = callee.getFunctionType().getNumInputs();
  if (static_cast<int64_t>(nInputs) != origin.arity)
    return success();  // not a captures+params evaluator layout
  return checkAgainst(callee, "evaluator", origin.offset,
                      saturated && origin.offset + newargs.size() == nInputs);
}

/// Checks that each entry of `functions` is a flat reference to an existing symbol, and that one named `Elm_Kernel_*`
/// is a `func.func`.
LogicalResult PapCreateGroupOp::verifySymbolUses(SymbolTableCollection &symbolTable) {
  auto funcs = getFunctions();
  for (Attribute a : funcs) {
    auto sym = dyn_cast<FlatSymbolRefAttr>(a);
    if (!sym)
      return emitOpError("functions attribute must contain FlatSymbolRefAttr entries");
    if (failed(verifySymRef(*this, sym, symbolTable, "sibling function")))
      return failure();
    auto fn = sym.getValue();
    if (fn.starts_with("Elm_Kernel_")) {
      if (!symbolTable.lookupNearestSymbolFrom<func::FuncOp>(*this, sym))
        return emitOpError("kernel function '") << fn
               << "' has no func.func declaration; compiler must emit one (CGEN_057)";
    }
  }
  // `fast_evaluators` needs no lookup of its own: `PapCreateGroupOp::verify` requires it to equal `functions`.
  return success();
}

/// Checks that `function` names an existing symbol.
LogicalResult AllocateClosureOp::verifySymbolUses(SymbolTableCollection &symbolTable) {
  return verifySymRef(*this, getFunctionAttr(), symbolTable, "function");
}

/// Checks that `function` names an existing symbol, and that one named `Elm_Kernel_*` is a `func.func`.
LogicalResult MakeClosureOp::verifySymbolUses(SymbolTableCollection &symbolTable) {
  if (failed(verifySymRef(*this, getFunctionAttr(), symbolTable, "function")))
    return failure();
  auto funcName = getFunctionAttr().getValue();
  if (funcName.starts_with("Elm_Kernel_")) {
    if (!symbolTable.lookupNearestSymbolFrom<func::FuncOp>(*this, getFunctionAttr()))
      return emitOpError("kernel function '") << funcName
             << "' has no func.func declaration; compiler must emit one (CGEN_057)";
  }
  return success();
}

/// Checks that `initializer`, when present, names an existing symbol.
LogicalResult GlobalOp::verifySymbolUses(SymbolTableCollection &symbolTable) {
  if (auto init = getInitializerAttr())
    return verifySymRef(*this, init, symbolTable, "initializer");
  return success();
}

/// Checks that `global` names an existing symbol, but not that the symbol is an `eco.global`.
LogicalResult LoadGlobalOp::verifySymbolUses(SymbolTableCollection &symbolTable) {
  return verifySymRef(*this, getGlobalAttr(), symbolTable, "global");
}

/// Checks that `global` names an existing symbol, but not that the symbol is an `eco.global`.
LogicalResult StoreGlobalOp::verifySymbolUses(SymbolTableCollection &symbolTable) {
  return verifySymRef(*this, getGlobalAttr(), symbolTable, "global");
}

//===----------------------------------------------------------------------===//
// Operation Verifiers
//===----------------------------------------------------------------------===//

/// Checks an `eco.case`.
///
/// There must be one alternative per tag. `case_kind` must agree with the scrutinee's type: `ctor` or `str` for
/// `!eco.value`, `bool` or `ctor` for `i1`, whose tags must be 0 or 1, `int` for `i64`, and `chr` for `i32`. No other
/// scrutinee type is accepted. A `str` case has one string pattern for each alternative except the last, which is the
/// default. The case must have at least one result, and each alternative must be one block that ends in an
/// `eco.yield` whose operand types equal the result types.
///
/// With the environment variable `ECO_LAX_CASE_VERIFY` set to any value, a yield type mismatch is a warning instead
/// of an error, so that invalid IR can still be printed for diagnosis.
LogicalResult CaseOp::verify() {
  if (getTags().size() != getAlternatives().size()) {
    return emitOpError("number of tags (")
           << getTags().size()
           << ") must match number of alternative regions ("
           << getAlternatives().size() << ")";
  }

  auto caseKindAttr = getCaseKindAttr();
  if (!caseKindAttr) {
    return emitOpError("requires 'case_kind' attribute");
  }
  StringRef caseKind = caseKindAttr.getValue();

  if (caseKind != "ctor" && caseKind != "int" &&
      caseKind != "chr" && caseKind != "str" && caseKind != "bool") {
    return emitOpError("invalid case_kind '") << caseKind
           << "'; expected one of 'ctor', 'int', 'chr', 'str', 'bool'";
  }

  Type scrutineeType = getScrutinee().getType();

  if (isa<eco::ValueType>(scrutineeType)) {
    if (caseKind != "ctor" && caseKind != "str") {
      return emitOpError("!eco.value scrutinee requires case_kind 'ctor' or 'str', got '")
             << caseKind << "'";
    }
  } else if (auto intType = dyn_cast<IntegerType>(scrutineeType)) {
    unsigned width = intType.getWidth();

    if (width == 1) {
      if (caseKind != "bool" && caseKind != "ctor") {
        return emitOpError("i1 scrutinee requires case_kind 'bool' or 'ctor', got '")
               << caseKind << "'";
      }
      for (int64_t tag : getTags()) {
        if (tag != 0 && tag != 1) {
          return emitOpError("i1 scrutinee requires tags in {0, 1}, got ")
                 << tag;
        }
      }
    } else if (width == 64) {
      if (caseKind != "int") {
        return emitOpError("i64 scrutinee requires case_kind 'int', got '")
               << caseKind << "'";
      }
    } else if (width == eco::kEcoCharBits) {
      if (caseKind != "chr") {
        return emitOpError("i32 (Char) scrutinee requires case_kind 'chr', got '")
               << caseKind << "'";
      }
    } else {
      return emitOpError("scrutinee must be !eco.value, i1, i32 (Char), or i64, got ")
             << scrutineeType;
    }
  } else {
    return emitOpError("scrutinee must be !eco.value, i1, i32 (Char), or i64, got ")
           << scrutineeType;
  }

  if (caseKind == "str") {
    auto patternsAttr = getStringPatternsAttr();
    if (!patternsAttr) {
      return emitOpError("case_kind 'str' requires 'string_patterns' attribute");
    }

    size_t numAlts = getAlternatives().size();
    size_t numPatterns = patternsAttr.size();

    if (numPatterns + 1 != numAlts) {
      return emitOpError("string_patterns has ")
             << numPatterns << " elements but expected " << (numAlts - 1)
             << " (one per non-default alternative)";
    }

    for (Attribute attr : patternsAttr) {
      if (!isa<StringAttr>(attr)) {
        return emitOpError("string_patterns must contain only string attributes");
      }
    }
  }

  auto resultTypes = getResultTypes();
  if (resultTypes.empty()) {
    return emitOpError("must have at least one result type; void cases are not supported");
  }

  size_t altIndex = 0;
  for (auto &region : getAlternatives()) {
    if (region.empty()) {
      return emitOpError("alternative region must not be empty");
    }
    if (!region.hasOneBlock()) {
      return emitOpError("alternative region must have exactly one block");
    }
    Block &block = region.front();
    if (block.empty()) {
      return emitOpError("alternative block must not be empty");
    }
    Operation *terminator = block.getTerminator();
    if (!terminator) {
      return emitOpError("alternative block must have a terminator");
    }

    if (!isa<YieldOp>(terminator)) {
      return emitOpError("alternative ")
             << altIndex << " must terminate with 'eco.yield', got '"
             << terminator->getName() << "'";
    }

    auto yieldOp = cast<YieldOp>(terminator);
    auto yieldTypes = yieldOp.getOperandTypes();
    if (yieldTypes.size() != resultTypes.size()) {
      return emitOpError("alternative ")
             << altIndex << " eco.yield has " << yieldTypes.size()
             << " operands but eco.case has " << resultTypes.size() << " results";
    }
    for (size_t i = 0; i < resultTypes.size(); ++i) {
      if (yieldTypes[i] != resultTypes[i]) {
        if (::getenv("ECO_LAX_CASE_VERIFY")) {
          mlir::emitWarning(getLoc())
              << "LAX: alternative " << altIndex << " eco.yield operand " << i
              << " has type " << yieldTypes[i] << " but eco.case result " << i
              << " has type " << resultTypes[i];
          continue;
        }
        return emitOpError("alternative ")
               << altIndex << " eco.yield operand " << i
               << " has type " << yieldTypes[i]
               << " but eco.case result " << i << " has type " << resultTypes[i];
      }
    }

    ++altIndex;
  }

  return success();
}

/// Checks that an `eco.yield` is inside an `eco.case` and that its operand types equal that case's result types.
/// `ECO_LAX_CASE_VERIFY` turns a type mismatch into a warning, as for `CaseOp::verify`.
LogicalResult YieldOp::verify() {
  // The `HasParent` trait in `Ops.td` already requires the direct parent to be an `eco.case`.
  auto parentCaseOp = (*this)->getParentOfType<CaseOp>();
  if (!parentCaseOp) {
    return emitOpError("must be inside an eco.case alternative region");
  }

  auto caseResultTypes = parentCaseOp.getResultTypes();
  auto yieldTypes = getOperandTypes();

  if (yieldTypes.size() != caseResultTypes.size()) {
    return emitOpError("has ") << yieldTypes.size()
           << " operands but parent eco.case has "
           << caseResultTypes.size() << " results";
  }

  for (size_t i = 0; i < caseResultTypes.size(); ++i) {
    if (yieldTypes[i] != caseResultTypes[i]) {
      if (::getenv("ECO_LAX_CASE_VERIFY")) {
        mlir::emitWarning(getLoc())
            << "LAX: operand " << i << " has type " << yieldTypes[i]
            << " but parent eco.case result " << i << " has type "
            << caseResultTypes[i];
        continue;
      }
      return emitOpError("operand ") << i << " has type " << yieldTypes[i]
             << " but parent eco.case result " << i
             << " has type " << caseResultTypes[i];
    }
  }

  return success();
}


/// Checks that a joinpoint's body region is not empty. A joinpoint's id must also be unique in its function, which is
/// not checked here.
LogicalResult JoinpointOp::verify() {
  if (getBody().empty()) {
    return emitOpError("body region must not be empty");
  }
  return success();
}

/// Checks that the constructor index of a null-cons word, a constant that stands for a constructor without fields,
/// is 0 to `NULL_CONS_MAX`, the values that the word's 10 index bits can hold.
LogicalResult ConstantNullConsOp::verify() {
  if (getTag() < 0 || getTag() > static_cast<int64_t>(NULL_CONS_MAX)) {
    return emitOpError("null-cons tag ")
           << getTag() << " outside the 10-bit null_cons_idx range [0, "
           << NULL_CONS_MAX << "] (HEAP_044)";
  }
  return success();
}

/// Checks that the level of a spare word is 1 to `NULL_CONS_MAX`. A spare word is the Empty constant with a level in
/// its index bits, and stands for the constructor without fields of some nullable types. Level 0 would be Empty
/// itself.
LogicalResult ConstantSpareOp::verify() {
  if (getLevel() < 1 || getLevel() > static_cast<int64_t>(NULL_CONS_MAX)) {
    return emitOpError("spare level ")
           << getLevel() << " outside [1, " << NULL_CONS_MAX << "] (HEAP_085)";
  }
  return success();
}

/// Checks that the constructor index `eco.tag_word` puts into a word is 0 to `NULL_CONS_MAX`, the values that the
/// word's 10 index bits can hold.
LogicalResult TagWordOp::verify() {
  if (getIndex() < 0 || getIndex() > static_cast<int64_t>(NULL_CONS_MAX))
    return emitOpError("index ") << getIndex() << " outside [0, " << NULL_CONS_MAX << "] (HEAP_086)";
  return success();
}

/// Checks that `eco.is_word` names an embedded constant: constant code 2 (Empty or a spare word) or 3 (a null-cons
/// word), with an index of 0 to `NULL_CONS_MAX`.
LogicalResult IsWordOp::verify() {
  if (getConstant() != 2 && getConstant() != 3)
    return emitOpError("constant code ") << getConstant() << " is neither 2 (Empty/spare) nor 3 (null-cons)";
  if (getIndex() < 0 || getIndex() > static_cast<int64_t>(NULL_CONS_MAX))
    return emitOpError("index ") << getIndex() << " outside [0, " << NULL_CONS_MAX << "] (HEAP_085)";
  return success();
}

//===----------------------------------------------------------------------===//
// Custom/Record slot kinds
//===----------------------------------------------------------------------===//

/// Reports an error if `op` carries `unboxed_bitmap`, `newargs_unboxed_bitmap` or `unboxed_bitmaps`.
///
/// It must be called only on an operation that does not declare these attributes. MLIR would keep one there as an
/// attribute that nothing reads, so a layout written in it would be silently ignored.
static LogicalResult rejectStaleBitmapAttr(Operation *op) {
  for (StringRef n : {"unboxed_bitmap", "newargs_unboxed_bitmap", "unboxed_bitmaps"})
    if (op->hasAttr(n))
      return op->emitOpError("stale attribute '") << n
             << "': regenerate the MLIR (slot_kinds replaced it; "
                "plans/wide-object-tail-kind-words.md Phase 3D)";
  return success();
}

/// Returns the slot kind of a field of type `t`: 1 for `i64`, 2 for `f64`, 3 for `i32`, and 0 (boxed) for any other
/// type, including `i1` and types that cannot be stored.
static uint8_t fieldKind(Type t) {
  if (t.isInteger(64)) return 1;
  if (t.isF64()) return 2;
  if (eco::isEcoCharType(t)) return 3;
  return 0;
}


/// Checks that `kinds` has one entry per type in `slots`, each the slot kind of that type. `what` names a field in
/// diagnostics.
///
/// A field of type `i1` is rejected, because a Bool must be boxed first. A field of kind 0 must be `!eco.value` or a
/// value-level aggregate: a tuple, record, custom or cons.
static LogicalResult verifySlotKinds(Operation *op, TypeRange slots,
                                     ArrayRef<int8_t> kinds, StringRef what) {
  if (kinds.size() != slots.size())
    return op->emitOpError("slot_kinds has ") << kinds.size()
           << " entries but there are " << slots.size() << " " << what << "s";
  for (unsigned i = 0; i < slots.size(); ++i) {
    Type t = slots[i];
    if (t.isInteger(1))
      return op->emitOpError(what) << " " << i
             << " has i1 type: Bool must be boxed to !eco.value before construction";
    const uint8_t k = fieldKind(t);
    if (k == 0 && !isa<eco::ValueType, eco::Tuple2Type, eco::Tuple3Type,
                        eco::RecordType, eco::CustomType, eco::ConsType>(t))
      return op->emitOpError(what) << " " << i
             << " has kind=boxed but non-boxed SSA type " << t;
    const int8_t want = kinds[i];
    if (want < 0 || want > 3)
      return op->emitOpError("slot_kinds[") << i << "] = " << int(want)
             << " is not a kind (0..3)";
    if (uint8_t(want) != k)
      return op->emitOpError("slot_kinds[") << i << "] = " << int(want)
             << " does not match operand type " << t << " (kind " << int(k) << ")";
  }
  return success();
}

/// Checks the construction of a custom type's value: no stale bitmap attribute, 1 to `CUSTOM_MAX_FIELDS` fields, one
/// operand per field, and slot kinds that match the operand types.
///
/// A constructor without fields is an embedded constant, such as the one `eco.constant.null_cons` makes. Building an
/// object for one would give the same value a second representation, and a comparison by word would find the two
/// different. `slot_kinds` is only checked: the lowerings take the kinds from the operand types.
LogicalResult CustomConstructOp::verify() {
  if (failed(rejectStaleBitmapAttr(getOperation())))
    return failure();
  if (getSize() == 0) {
    return emitOpError(
        "0-field custom construction is forbidden (CGEN_079): nullary "
        "constructors are embedded null-cons constants — emit "
        "eco.constant.null_cons instead");
  }

  int64_t size = getSize();
  if (static_cast<int64_t>(getFields().size()) != size) {
    return emitOpError("number of operands (")
           << getFields().size()
           << ") must equal size attribute ("
           << size << ")";
  }

  if (size > static_cast<int64_t>(Elm::CUSTOM_MAX_FIELDS)) {
    return emitOpError("size (") << size << ") exceeds Custom's "
           << Elm::CUSTOM_MAX_FIELDS << "-field limit (HEAP_019)";
  }

  return verifySlotKinds(getOperation(), getFields().getTypes(),
                         getSlotKinds(), "field");
}

/// Checks the construction of a record: no stale bitmap attribute, one operand per field, at most `RECORD_MAX_FIELDS`
/// fields, and slot kinds that match the operand types. `slot_kinds` is only checked: the lowerings take the kinds
/// from the operand types.
LogicalResult RecordConstructOp::verify() {
  if (failed(rejectStaleBitmapAttr(getOperation())))
    return failure();
  int64_t fieldCount = getFieldCount();
  if (static_cast<int64_t>(getFields().size()) != fieldCount) {
    return emitOpError("number of operands (")
           << getFields().size()
           << ") must equal field_count attribute ("
           << fieldCount << ")";
  }

  if (fieldCount > static_cast<int64_t>(Elm::RECORD_MAX_FIELDS)) {
    return emitOpError("field_count (") << fieldCount << ") exceeds Record's "
           << Elm::RECORD_MAX_FIELDS << "-field limit (HEAP_019)";
  }

  return verifySlotKinds(getOperation(), getFields().getTypes(),
                         getSlotKinds(), "field");
}

//===----------------------------------------------------------------------===//
// Tuple / Cons header kinds
//===----------------------------------------------------------------------===//

/// Returns the slot kind of a tuple field or cons head of type `t`. Reports an error on `op` and fails when `t` is
/// `i1`, or is neither a primitive, `!eco.value` nor a value-level aggregate. `what` names the operand in
/// diagnostics.
static FailureOr<uint8_t> heapOperandKind(Operation *op, Type t,
                                          StringRef what) {
  if (t.isInteger(1)) {
    op->emitOpError(what)
        << " has i1 type: Bool must be boxed to !eco.value before construction";
    return failure();
  }
  const uint8_t k = fieldKind(t);
  if (k == 0 && !isa<eco::ValueType, eco::Tuple2Type, eco::Tuple3Type,
                      eco::RecordType, eco::CustomType, eco::ConsType>(t)) {
    op->emitOpError(what) << " has kind=boxed but non-boxed SSA type " << t;
    return failure();
  }
  return k;
}

/// Checks that a tuple's `bitmap` holds the slot kinds of `slots`, slot `i` in bits `2i` and `2i+1`, and no other
/// bit.
///
/// The native lowering copies the bitmap into the heap header but stores each field by its SSA type. With a wrong
/// bitmap the collector would trace a raw number as a reference or skip a real one.
static LogicalResult verifyTupleBitmap(Operation *op, TypeRange slots,
                                       int64_t bitmap) {
  int64_t want = 0;
  for (auto [i, t] : llvm::enumerate(slots)) {
    FailureOr<uint8_t> k =
        heapOperandKind(op, t, ("operand " + Twine(i)).str());
    if (failed(k))
      return failure();
    want |= int64_t(*k) << (2 * i);
  }
  if (bitmap != want)
    return op->emitOpError("unboxed_bitmap = ") << bitmap
           << " does not match the operand types (expected " << want
           << "; 2 bits per slot: 0 boxed, 1 i64, 2 f64, 3 i32) (CGEN_026)";
  return success();
}

/// Checks that the pair's `unboxed_bitmap` matches its operand types.
LogicalResult Tuple2ConstructOp::verify() {
  Type slots[2] = {getA().getType(), getB().getType()};
  return verifyTupleBitmap(getOperation(), slots, getUnboxedBitmap());
}

/// Checks that the triple's `unboxed_bitmap` matches its operand types.
LogicalResult Tuple3ConstructOp::verify() {
  Type slots[3] = {getA().getType(), getB().getType(), getC().getType()};
  return verifyTupleBitmap(getOperation(), slots, getUnboxedBitmap());
}

/// Checks that a cons cell's `head_kind` is the slot kind of its head's type, and that `head_unboxed` is true exactly
/// when that kind is not 0. The native lowering copies `head_kind` into the heap header but stores the head by its
/// type.
LogicalResult ListConstructOp::verify() {
  FailureOr<uint8_t> k =
      heapOperandKind(getOperation(), getHead().getType(), "head");
  if (failed(k))
    return failure();
  if (getHeadKind() != int64_t(*k))
    return emitOpError("head_kind = ") << getHeadKind()
           << " does not match head type " << getHead().getType()
           << " (kind " << int(*k) << ") (CGEN_026)";
  if (getHeadUnboxed() != (*k != 0))
    return emitOpError("head_unboxed = ") << getHeadUnboxed()
           << " disagrees with head_kind = " << getHeadKind();
  return success();
}

//===----------------------------------------------------------------------===//
// Closure slot kinds
//===----------------------------------------------------------------------===//

/// Returns the slot kind of a closure operand of type `t`. The mapping is the same as that of `fieldKind`.
static uint8_t operandKind(Type t) {
  if (t.isInteger(64)) return 1;
  if (t.isF64()) return 2;
  if (eco::isEcoCharType(t)) return 3;
  return 0;
}

/// Checks that each of `operands`, to be stored in a closure, is `!eco.value`, `i64`, `f64` or `i32`, and that
/// `kinds` has one entry per operand, equal to its slot kind. `what` names an operand in diagnostics.
///
/// An `i1` operand is rejected because a Bool must be boxed. An aggregate is rejected as well.
static LogicalResult verifyClosureKinds(Operation *op, ValueRange operands,
                                        ArrayRef<int8_t> kinds, const char *what) {
  for (auto [i, v] : llvm::enumerate(operands)) {
    Type ty = v.getType();
    if (ty.isInteger(1))
      return op->emitOpError(StringRef(what) == "capture" ? "captured" : what)
             << " Bool (i1) at index " << i
             << " violates REP_CLOSURE_001: Bool must be boxed to !eco.value "
                "at closure boundary";
    if (operandKind(ty) == 0 && !isa<eco::ValueType>(ty))
      return op->emitOpError(what) << " " << i
             << " has kind=boxed but non-boxed SSA type " << ty;
  }
  if (kinds.size() != operands.size())
    return op->emitOpError("slot_kinds length (") << kinds.size()
           << ") != " << what << " count (" << operands.size() << ")";
  for (auto [i, v] : llvm::enumerate(operands)) {
    int k = kinds[i];
    if (k < 0 || k > 3 || uint8_t(k) != operandKind(v.getType()))
      return op->emitOpError(what) << " " << i << " slot_kinds " << k
             << " does not match SSA type " << v.getType();
  }
  return success();
}

/// The largest arity a closure may have, which is the most that the arity field of a closure's header can hold.
static constexpr int64_t kClosureMaxArity = Elm::CLOSURE_MAX_ARITY;
/// The largest number of values a closure may capture. It is one less than the largest arity, because a closure must
/// have at least one parameter left to fill.
static constexpr int64_t kClosureMaxCaptures = Elm::CLOSURE_MAX_ARITY - 1;

/// Checks a closure creation: no stale bitmap attribute, a `_fast_evaluator` equal to `function` when present, as
/// many captured operands as `num_captured`, fewer captures than `arity`, both within the closure limits, and slot
/// kinds that match the captured operands. The function itself is checked in `verifySymbolUses`.
LogicalResult PapCreateOp::verify() {
  if (failed(rejectStaleBitmapAttr(getOperation())))
    return failure();
  if (auto fast = get_fastEvaluatorAttr()) {
    if (fast != getFunctionAttr())
      return emitOpError("_fast_evaluator '") << fast.getValue()
             << "' must equal function '" << getFunction() << "'";
  }

  int64_t numCaptured = getNumCaptured();
  int64_t capturedCount = static_cast<int64_t>(getCaptured().size());
  if (capturedCount != numCaptured) {
    return emitOpError("number of captured operands (")
           << capturedCount
           << ") must match num_captured attribute ("
           << numCaptured << ")";
  }

  int64_t arity = getArity();
  if (numCaptured >= arity) {
    return emitOpError("num_captured (")
           << numCaptured
           << ") must be less than arity ("
           << arity << ")";
  }

  if (numCaptured > kClosureMaxCaptures) {
    return emitOpError("num_captured (")
           << numCaptured
           << ") exceeds closure capture limit (" << kClosureMaxCaptures << ")";
  }
  if (arity > kClosureMaxArity) {
    return emitOpError("arity (")
           << arity
           << ") exceeds closure arity limit (" << kClosureMaxArity << ")";
  }

  if (failed(verifyClosureKinds(getOperation(), getCaptured(), getSlotKinds(),
                                "capture")))
    return failure();

  return success();
}

/// Checks a closure application on its own, without looking at where the closure came from.
///
/// There must be no stale bitmap attribute, no more new arguments than the closure arity limit, and slot kinds that
/// match the arguments. With `remaining_arity` (typed mode), an application with fewer arguments than that must yield
/// `!eco.value`, the new closure, and any other must yield `!eco.value` or a primitive (`i64`, `f64` or `i32`).
/// Without it (generic mode), the closure's header decides at run time whether there are enough arguments to run the
/// function, and the result may be `!eco.value` or a primitive. The comparison with the evaluator's signature is in
/// `verifySymbolUses`.
LogicalResult PapExtendOp::verify() {
  if (failed(rejectStaleBitmapAttr(getOperation())))
    return failure();
  auto newargs = getNewargs();

  if (newargs.size() > static_cast<size_t>(kClosureMaxArity)) {
    return emitOpError("newargs count (")
           << newargs.size()
           << ") exceeds closure arity limit (" << kClosureMaxArity << ")";
  }

  if (failed(verifyClosureKinds(getOperation(), newargs, getSlotKinds(),
                                "newarg")))
    return failure();

  // A primitive result in generic mode is a promise from the compiler that there are enough arguments at run time;
  // nothing here can check it.
  auto remainingArityAttr = getRemainingArityAttr();
  if (!remainingArityAttr) {
    Type resultType = getResult().getType();
    bool isBoxed = isa<eco::ValueType>(resultType);
    bool isPrimitive = resultType.isInteger(64) || resultType.isF64()
                       || eco::isEcoCharType(resultType);
    if (!isBoxed && !isPrimitive) {
      return emitOpError("generic-mode papExtend (no remaining_arity) must "
                         "have !eco.value or primitive (i64/f64/i32) result "
                         "type, got ") << resultType;
    }
    return success();
  }

  Type resultType = getResult().getType();
  int64_t remainingArity = remainingArityAttr.getInt();
  if (static_cast<int64_t>(newargs.size()) < remainingArity) {
    if (!isa<eco::ValueType>(resultType))
      return emitOpError("partial typed-mode papExtend (")
             << newargs.size() << " of " << remainingArity
             << " remaining args) must have !eco.value (closure) result type, got "
             << resultType;
  } else if (!isa<eco::ValueType>(resultType) && !resultType.isInteger(64) &&
             !resultType.isF64() && !eco::isEcoCharType(resultType)) {
    return emitOpError("saturated typed-mode papExtend must have !eco.value "
                       "or primitive (i64/f64/i32) result type, got ")
           << resultType;
  }
  return success();
}

/// Checks a group of sibling closures created together, which may capture one another.
///
/// A cross edge is a triple (producer, consumer, slot): sibling `consumer` captures sibling `producer` in its capture
/// slot `slot`. In each sibling, the captures that are not siblings come first, `capture_counts[i]` of them. They are
/// the op's operands, sibling by sibling in order. The slots after them hold sibling closures.
///
/// The checks are:
///
/// - there is no stale bitmap attribute, and there are at least two siblings;
/// - each per-sibling array has one entry per sibling, and `functions` equals `fast_evaluators`;
/// - `cross_edges` consists of whole triples, each with a producer and a consumer in range, and a slot within the
///   consumer's captures whose kind is boxed;
/// - no entry of `capture_counts` is negative;
/// - `num_captured` is `capture_counts` plus the number of cross edges into the sibling, is less than the arity, and
///   both are within the closure limits;
/// - there are as many operands as `capture_counts` adds up to;
/// - each sibling's `slot_kinds` is a `DenseI8ArrayAttr` of `num_captured` entries that match the operands, with 0
///   for each sibling slot.
///
/// That cross edges into one sibling name different slots, and only the slots after its operands, is not checked.
LogicalResult PapCreateGroupOp::verify() {
  // The integer casts below are safe: `Ops.td` declares those arrays as `I64ArrayAttr`, and the generated checks,
  // which run before this function, reject any other element.
  if (failed(rejectStaleBitmapAttr(getOperation())))
    return failure();
  const size_t numSiblings = getClosures().size();
  if (numSiblings < 2)
    return emitOpError("expects at least 2 siblings, got ") << numSiblings;

  auto functions = getFunctions();
  auto fastEvaluators = getFastEvaluators();
  auto arities = getArities();
  auto numCaptured = getNumCaptured();
  auto slotKinds = getSlotKinds();
  auto captureCounts = getCaptureCounts();
  auto crossEdges = getCrossEdges();

  if (functions.size() != numSiblings ||
      fastEvaluators.size() != numSiblings ||
      arities.size() != numSiblings ||
      numCaptured.size() != numSiblings ||
      slotKinds.size() != numSiblings ||
      captureCounts.size() != numSiblings) {
    return emitOpError("per-sibling attribute arrays must all have length ")
           << numSiblings;
  }
  for (size_t i = 0; i < numSiblings; ++i)
    if (functions[i] != fastEvaluators[i])
      return emitOpError("functions[") << i << "] must equal fast_evaluators["
             << i << "]";
  for (size_t i = 0; i < numSiblings; ++i)
    if (!isa<DenseI8ArrayAttr>(slotKinds[i]))
      return emitOpError("slot_kinds[") << i << "] must be a DenseI8ArrayAttr";
  auto siblingKinds = [&](size_t i) -> ArrayRef<int8_t> {
    return cast<DenseI8ArrayAttr>(slotKinds[i]).asArrayRef();
  };

  if (crossEdges.size() % 3 != 0)
    return emitOpError("cross_edges must be flat triples, length ")
           << crossEdges.size() << " is not a multiple of 3";

  SmallVector<int64_t, 8> crossEdgeInDegree(numSiblings, 0);
  for (size_t i = 0; i < crossEdges.size(); i += 3) {
    int64_t producer = cast<IntegerAttr>(crossEdges[i]).getInt();
    int64_t consumer = cast<IntegerAttr>(crossEdges[i + 1]).getInt();
    int64_t slot = cast<IntegerAttr>(crossEdges[i + 2]).getInt();
    if (producer < 0 || producer >= static_cast<int64_t>(numSiblings))
      return emitOpError("cross_edges producer ") << producer << " out of range";
    if (consumer < 0 || consumer >= static_cast<int64_t>(numSiblings))
      return emitOpError("cross_edges consumer ") << consumer << " out of range";
    int64_t consumerCap = cast<IntegerAttr>(numCaptured[consumer]).getInt();
    if (slot < 0 || slot >= consumerCap)
      return emitOpError("cross_edges slot ") << slot
             << " out of range for consumer " << consumer
             << " with num_captured " << consumerCap;
    {
      ArrayRef<int8_t> ks = siblingKinds(consumer);
      if (slot < static_cast<int64_t>(ks.size()) && ks[slot] != 0)
        return emitOpError("cross-edge consumer ") << consumer
               << " slot " << slot << " must be boxed (slot_kinds is "
               << int(ks[slot]) << ")";
    }
    crossEdgeInDegree[consumer] += 1;
  }

  int64_t totalCaptures = 0;
  for (size_t i = 0; i < numSiblings; ++i) {
    int64_t cap = cast<IntegerAttr>(numCaptured[i]).getInt();
    int64_t cc = cast<IntegerAttr>(captureCounts[i]).getInt();
    if (cc < 0)
      return emitOpError("capture_counts[") << i << "] is negative";
    if (cap != cc + crossEdgeInDegree[i])
      return emitOpError("sibling ") << i << " num_captured (" << cap
             << ") must equal capture_counts (" << cc
             << ") + cross-edge in-degree (" << crossEdgeInDegree[i] << ")";
    int64_t arity = cast<IntegerAttr>(arities[i]).getInt();
    if (cap >= arity)
      return emitOpError("sibling ") << i << " num_captured (" << cap
             << ") must be less than arity (" << arity << ")";
    if (cap > kClosureMaxCaptures)
      return emitOpError("sibling ") << i << " num_captured (" << cap
             << ") exceeds closure capture limit (" << kClosureMaxCaptures << ")";
    if (arity > kClosureMaxArity)
      return emitOpError("sibling ") << i << " arity ("
             << arity << ") exceeds closure arity limit (" << kClosureMaxArity << ")";
    totalCaptures += cc;
  }

  int64_t operandCount = static_cast<int64_t>(getOperands().size());
  if (operandCount != totalCaptures)
    return emitOpError("operand count (")
           << operandCount
           << ") must equal sum of capture_counts ("
           << totalCaptures << ")";

  auto captures = getOperands();
  size_t operandCursor = 0;
  for (size_t i = 0; i < numSiblings; ++i) {
    int64_t cc = cast<IntegerAttr>(captureCounts[i]).getInt();
    auto sibCaptures = captures.slice(operandCursor, static_cast<size_t>(cc));
    {
      ArrayRef<int8_t> ks = siblingKinds(i);
      int64_t cap = cast<IntegerAttr>(numCaptured[i]).getInt();
      if (static_cast<int64_t>(ks.size()) != cap)
        return emitOpError("slot_kinds[") << i << "] length (" << ks.size()
               << ") != num_captured (" << cap << ")";
      if (failed(verifyClosureKinds(getOperation(), sibCaptures,
                                    ks.take_front(static_cast<size_t>(cc)),
                                    "capture")))
        return failure();
      for (int64_t j = cc; j < cap; ++j)
        if (ks[j] != 0)
          return emitOpError("sibling ") << i << " slot " << j
                 << " holds a sibling closure and must be boxed (slot_kinds is "
                 << int(ks[j]) << ")";
    }
    operandCursor += cc;
  }

  return success();
}

/// Checks a read of a closure's captured value. The index must not be negative. When the operand is a
/// `!eco.closure_env`, the index must be within its captures and the result type must be the capture's type. A
/// `!eco.value` operand does not show how many captures it has, so the index is not checked against them.
LogicalResult ProjectClosureOp::verify() {
  int64_t index = getIndex();
  if (index < 0) {
    return emitOpError("index must be non-negative, got ") << index;
  }

  Type closureType = getClosure().getType();
  if (auto envTy = dyn_cast<eco::ClosureEnvType>(closureType)) {
    if (static_cast<size_t>(index) >= envTy.getCaptures().size()) {
      return emitOpError("index ") << index
             << " out of range for closure env with "
             << envTy.getCaptures().size() << " captures";
    }
    Type expected = envTy.getCaptures()[index];
    if (getResult().getType() != expected) {
      return emitOpError("result type ") << getResult().getType()
             << " does not match env slot type " << expected
             << " at index " << index;
    }
  } else if (!isa<eco::ValueType>(closureType)) {
    return emitOpError("closure operand must be !eco.value or !eco.closure_env");
  }

  return success();
}

/// Checks a call's attributes against its form.
///
/// `eco.cse_safe` is accepted only on a direct call that is not `musttail`. A direct call, one with `callee`, must
/// not have `remaining_arity`; its signature is checked in `verifySymbolUses`. An indirect call applies its first
/// operand, which must be `!eco.value`, to the rest, and its `remaining_arity` must be present, positive and equal to
/// the number of those other operands.
LogicalResult CallOp::verify() {
  auto operands = getOperands();
  auto calleeAttr = getCalleeAttr();
  auto remainingArityAttr = getRemainingArityAttr();

  if ((*this)->hasAttr(kCseSafeAttrName)) {
    if (!calleeAttr)
      return emitOpError("'eco.cse_safe' is only valid on a direct call "
                         "(requires the 'callee' attribute)");
    auto musttail = getMusttail();
    if (musttail && *musttail)
      return emitOpError("'eco.cse_safe' must not be set on a musttail call");
  }

  if (calleeAttr) {
    if (remainingArityAttr) {
      return emitOpError("must not have both 'callee' and 'remaining_arity' attributes");
    }

    return success();
  }

  if (operands.empty()) {
    return emitOpError("indirect call must have at least one operand (closure)");
  }

  Value closure = operands.front();
  if (!isa<eco::ValueType>(closure.getType())) {
    return emitOpError("first operand of indirect call must be !eco.value (closure)");
  }

  if (!remainingArityAttr) {
    return emitOpError("indirect call must specify 'remaining_arity' attribute");
  }

  int64_t remainingArity = remainingArityAttr.getValue().getSExtValue();
  unsigned numNewArgs = operands.size() - 1;

  if (remainingArity <= 0) {
    return emitOpError("remaining_arity must be > 0, got ") << remainingArity;
  }

  if (remainingArity != static_cast<int64_t>(numNewArgs)) {
    return emitOpError("remaining_arity (") << remainingArity
           << ") must equal number of new arguments (" << numNewArgs << ")";
  }

  return success();
}

//===----------------------------------------------------------------------===//
// MemoryEffectOpInterface: CallOp
//===----------------------------------------------------------------------===//

/// Appends a call's memory effects to `effects`: none when it carries `eco.cse_safe`, and otherwise a read and a
/// write of the default resource.
///
/// The effects of a call without the attribute must be listed: MLIR takes an operation that has this interface and
/// lists nothing to be free of memory effects, so any unused call could be erased.
void CallOp::getEffects(
    SmallVectorImpl<MemoryEffects::EffectInstance> &effects) {
    if ((*this)->hasAttr(kCseSafeAttrName))
        return;

    effects.emplace_back(MemoryEffects::Read::get());
    effects.emplace_back(MemoryEffects::Write::get());
}

//===----------------------------------------------------------------------===//
// Projection layouts
//===----------------------------------------------------------------------===//
//
// With the setting `projectionLayouts`, which the compiler's JVM profile turns on, each projection from a record,
// constructor or tuple states the layout of the object it reads: one slot kind per slot. A construct's operand types
// give its layout. A projection from an `!eco.value` has no operand that does, so the attribute is the only source.
// Without the attribute these checks do nothing.

/// Checks a projection's `layout`, when it has one. The layout must have exactly `maxSlots` entries if `exact`, and
/// otherwise 1 to `maxSlots`, each a slot kind. `index` must be within it, and the kind there must be the one of
/// `resultTy`. `indexName` names the index in diagnostics.
///
/// An `i1` result is rejected: a Bool field is boxed, so it is read as `!eco.value` and then unboxed.
/// `constructKinds` holds the slot kinds of the construct that defines the operand, and `layout` must equal it when it
/// is not empty. It is empty if the operand is not defined directly by a construct, if that construct has no fields, or
/// if the projection can belong to another constructor (`CustomProjectOp::verify`).
static LogicalResult verifyProjectionLayout(Operation *op, std::optional<ArrayRef<int8_t>> layout, int64_t index,
                                            StringRef indexName, Type resultTy, int64_t maxSlots, bool exact,
                                            ArrayRef<int8_t> constructKinds) {
    if (!layout)
        return success();
    const int64_t n = static_cast<int64_t>(layout->size());
    if (exact ? n != maxSlots : (n == 0 || n > maxSlots))
        return op->emitOpError("layout has ") << n << " entries; expected "
               << (exact ? "exactly " : "1 to ") << maxSlots << " (JVM_CGEN_009)";
    for (int64_t i = 0; i < n; ++i) {
        const int8_t k = (*layout)[i];
        if (k < 0 || k > 3)
            return op->emitOpError("layout[") << i << "] = " << int(k) << " is not a kind (0..3)";
    }
    if (index < 0 || index >= n)
        return op->emitOpError(indexName) << " " << index << " is outside layout of " << n
               << " entries (JVM_CGEN_009)";
    if (resultTy.isInteger(1))
        return op->emitOpError("has i1 result with a layout: a Bool field is boxed and is read as !eco.value "
                               "(JVM_CGEN_009)");
    const uint8_t want = fieldKind(resultTy);
    if (uint8_t((*layout)[index]) != want)
        return op->emitOpError("layout[") << index << "] = " << int((*layout)[index])
               << " does not match result type " << resultTy << " (kind " << int(want) << ") (JVM_CGEN_009)";
    if (!constructKinds.empty() && ArrayRef<int8_t>(*layout) != constructKinds)
        return op->emitOpError("layout differs from the slot kinds of the construct that defines the operand "
                               "(JVM_CGEN_009)");
    return success();
}

/// Returns the slot kinds in the `bitmap` of a tuple of `arity` fields, slot `i` from bits `2i` and `2i+1`.
static SmallVector<int8_t, 3> tupleBitmapKinds(int64_t bitmap, unsigned arity) {
    SmallVector<int8_t, 3> kinds;
    for (unsigned i = 0; i < arity; ++i)
        kinds.push_back(static_cast<int8_t>((bitmap >> (2 * i)) & 3));
    return kinds;
}

/// Checks a record projection's `layout`, if it has one.
LogicalResult RecordProjectOp::verify() {
    SmallVector<int8_t> ctorKinds;
    if (auto c = getRecord().getDefiningOp<eco::RecordConstructOp>())
        ctorKinds.assign(c.getSlotKinds().begin(), c.getSlotKinds().end());
    return verifyProjectionLayout(getOperation(), getLayout(), static_cast<int64_t>(getFieldIndex()),
                                  "field_index", getResult().getType(),
                                  static_cast<int64_t>(Elm::RECORD_MAX_FIELDS), false, ctorKinds);
}

/// Checks the `layout` of a projection from a constructor, if it has one.
///
/// The layout is compared with the construct's only in the construct's own block, where the projection always runs. In
/// another block it can be in the branch for another constructor of the type, which has a layout of its own. Such a
/// branch never runs, but it is valid: inlining puts a `case` next to a construct, and not every such `case` is folded.
/// Whether the branch is one of those cannot be told in general, since `eco.get_tag` of a construct folds to a constant.
LogicalResult CustomProjectOp::verify() {
    SmallVector<int8_t> ctorKinds;
    auto c = getContainer().getDefiningOp<eco::CustomConstructOp>();
    if (c && c->getBlock() == getOperation()->getBlock())
        ctorKinds.assign(c.getSlotKinds().begin(), c.getSlotKinds().end());
    return verifyProjectionLayout(getOperation(), getLayout(), static_cast<int64_t>(getFieldIndex()),
                                  "field_index", getResult().getType(),
                                  static_cast<int64_t>(Elm::CUSTOM_MAX_FIELDS), false, ctorKinds);
}

/// Checks a pair projection's `layout`, if it has one.
LogicalResult Tuple2ProjectOp::verify() {
    SmallVector<int8_t, 3> ctorKinds;
    if (auto c = getTuple().getDefiningOp<eco::Tuple2ConstructOp>())
        ctorKinds = tupleBitmapKinds(c.getUnboxedBitmap(), 2);
    return verifyProjectionLayout(getOperation(), getLayout(), static_cast<int64_t>(getField()), "field",
                                  getResult().getType(), 2, true, ctorKinds);
}

/// Checks a triple projection's `layout`, if it has one.
LogicalResult Tuple3ProjectOp::verify() {
    SmallVector<int8_t, 3> ctorKinds;
    if (auto c = getTuple().getDefiningOp<eco::Tuple3ConstructOp>())
        ctorKinds = tupleBitmapKinds(c.getUnboxedBitmap(), 3);
    return verifyProjectionLayout(getOperation(), getLayout(), static_cast<int64_t>(getField()), "field",
                                  getResult().getType(), 3, true, ctorKinds);
}

//===----------------------------------------------------------------------===//
// Projection Folders
//===----------------------------------------------------------------------===//
//
// A projection whose operand is defined directly by a construct op folds to the construct's operand:
//
//   eco.project.X %c[i]  where %c = eco.construct.X(..., f_i, ...)   ==>   f_i
//   eco.get_tag %c       where %c = eco.construct.custom {tag = N}   ==>   N
//
// The folds of `eco.project.list_head` and `eco.project.list_tail` are made only when `listFoldsEnabled` returns true.
//
// This relies on the object not being modified between construction and projection. The operand already dominates
// the projection, because it dominates the construct.
//
// The operand is the projected value only when the two have the same type. A construct accepts a value-level aggregate
// in a boxed slot, while the projection may yield that field as an `!eco.value`. Then no fold is made.

/// Returns `fields[index]` when `index` is within `declaredCount`, `fields` has at least that many entries, and the
/// field's type is `resultTy`. Returns a null value otherwise, which means that there is no fold.
static Value foldConstructedField(ValueRange fields, int64_t declaredCount,
                                  int64_t index, Type resultTy) {
    if (index < 0 || index >= declaredCount)
        return {};
    if (static_cast<int64_t>(fields.size()) < declaredCount)
        return {};
    Value f = fields[index];
    if (f.getType() != resultTy)
        return {};
    return f;
}

/// Folds a projection whose operand is defined directly by an `eco.construct.custom` to the projected field operand.
OpFoldResult CustomProjectOp::fold(FoldAdaptor) {
    auto ctor = getContainer().getDefiningOp<eco::CustomConstructOp>();
    if (!ctor)
        return {};
    // The accessors return `uint64_t`; the cast lets the guard's negative test catch a wrapped value.
    return foldConstructedField(ctor.getFields(),
                                static_cast<int64_t>(ctor.getSize()),
                                static_cast<int64_t>(getFieldIndex()),
                                getResult().getType());
}

/// Folds a projection whose operand is defined directly by an `eco.construct.record` to the projected field operand.
OpFoldResult RecordProjectOp::fold(FoldAdaptor) {
    auto ctor = getRecord().getDefiningOp<eco::RecordConstructOp>();
    if (!ctor)
        return {};
    return foldConstructedField(ctor.getFields(),
                                static_cast<int64_t>(ctor.getFieldCount()),
                                static_cast<int64_t>(getFieldIndex()),
                                getResult().getType());
}

/// Folds a pair projection whose operand is defined directly by its construct op to the projected field operand.
OpFoldResult Tuple2ProjectOp::fold(FoldAdaptor) {
    auto ctor = getTuple().getDefiningOp<eco::Tuple2ConstructOp>();
    if (!ctor)
        return {};
    SmallVector<Value, 2> fields{ctor.getA(), ctor.getB()};
    return foldConstructedField(fields, 2, static_cast<int64_t>(getField()),
                                getResult().getType());
}

/// Folds a triple projection whose operand is defined directly by its construct op to the projected field operand.
OpFoldResult Tuple3ProjectOp::fold(FoldAdaptor) {
    auto ctor = getTuple().getDefiningOp<eco::Tuple3ConstructOp>();
    if (!ctor)
        return {};
    SmallVector<Value, 3> fields{ctor.getA(), ctor.getB(), ctor.getC()};
    return foldConstructedField(fields, 3, static_cast<int64_t>(getField()),
                                getResult().getType());
}

/// Returns whether the list head and tail folds are on: true when `ECO_MLIR_FOLD_LIST` is set to a non-empty value
/// other than `0`. The variable is read once per process.
///
/// They are off by default.
static bool listFoldsEnabled() {
    static const bool on = [] {
        const char *e = ::getenv("ECO_MLIR_FOLD_LIST");
        return e && *e && !(e[0] == '0' && e[1] == '\0');
    }();
    return on;
}

/// Folds the head of a cons cell defined directly by `eco.construct.list` to its head operand, when list folds
/// are on.
OpFoldResult ListHeadOp::fold(FoldAdaptor) {
    if (!listFoldsEnabled())
        return {};
    auto ctor = getList().getDefiningOp<eco::ListConstructOp>();
    if (!ctor)
        return {};
    // Type equality also implies the slot kind, because `ListConstructOp::verify` ties `head_kind` to the head type.
    SmallVector<Value, 1> f{ctor.getHead()};
    return foldConstructedField(f, 1, 0, getResult().getType());
}

/// Folds the tail of a cons cell defined directly by `eco.construct.list` to its tail operand, when list folds
/// are on.
OpFoldResult ListTailOp::fold(FoldAdaptor) {
    if (!listFoldsEnabled())
        return {};
    auto ctor = getList().getDefiningOp<eco::ListConstructOp>();
    if (!ctor)
        return {};
    SmallVector<Value, 1> f{ctor.getTail()};
    return foldConstructedField(f, 1, 0, getResult().getType());
}

/// Folds the tag of a value defined directly by an `eco.construct.custom` to that construct's `tag`, as an attribute
/// that the code calling the folder turns into a constant.
OpFoldResult GetTagOp::fold(FoldAdaptor) {
    auto ctor = getValue().getDefiningOp<eco::CustomConstructOp>();
    if (!ctor)
        return {};
    // At run time the tag of a custom object is the constructor index stored by the construct.
    return IntegerAttr::get(getResult().getType(),
                            static_cast<int64_t>(ctor.getTag()));
}

//===----------------------------------------------------------------------===//
// Value-level Aggregate Op Verifiers
//===----------------------------------------------------------------------===//
//
// A value-level aggregate (`!eco.tuple2`, `!eco.record`, `!eco.closure_env` and the others) is an SSA value whose
// type lists the types of its elements, which `!eco.value` hides.

/// Checks that `actual` has the same length as `expected` and equal types in order. `label` names an element in
/// diagnostics.
static LogicalResult verifyAggElements(Operation *op,
                                       ArrayRef<Type> actual,
                                       ArrayRef<Type> expected,
                                       StringRef label) {
  if (actual.size() != expected.size()) {
    return op->emitOpError(label) << " count " << actual.size()
           << " does not match result aggregate element count "
           << expected.size();
  }
  for (size_t i = 0; i < actual.size(); ++i) {
    if (actual[i] != expected[i]) {
      return op->emitOpError(label) << " " << i << " has SSA type "
             << actual[i] << " but result aggregate expects "
             << expected[i];
    }
  }
  return success();
}

/// Checks that the operand types equal the element types of the resulting pair type.
LogicalResult Tuple2MakeOp::verify() {
  auto resTy = cast<eco::Tuple2Type>(getResult().getType());
  Type expected[2] = { resTy.getFirst(), resTy.getSecond() };
  Type actual[2]   = { getA().getType(), getB().getType() };
  return verifyAggElements(getOperation(), actual, expected, "operand");
}

/// Checks that the operand types equal the element types of the resulting triple type.
LogicalResult Tuple3MakeOp::verify() {
  auto resTy = cast<eco::Tuple3Type>(getResult().getType());
  Type expected[3] = { resTy.getFirst(), resTy.getSecond(), resTy.getThird() };
  Type actual[3]   = { getA().getType(), getB().getType(), getC().getType() };
  return verifyAggElements(getOperation(), actual, expected, "operand");
}

/// Checks that the field operand types equal the field types of the resulting record type.
LogicalResult RecordMakeOp::verify() {
  auto resTy = cast<eco::RecordType>(getResult().getType());
  SmallVector<Type, 8> actual;
  for (Value f : getFields()) actual.push_back(f.getType());
  return verifyAggElements(getOperation(), actual, resTy.getFields(), "field");
}

/// Checks that the field operand types equal the field types of the resulting custom type, and that the tag is 0 to
/// 65535, because a heap object has 16 bits for it.
LogicalResult CustomMakeOp::verify() {
  auto resTy = cast<eco::CustomType>(getResult().getType());
  SmallVector<Type, 8> actual;
  for (Value f : getFields()) actual.push_back(f.getType());
  if (failed(verifyAggElements(getOperation(), actual, resTy.getFields(), "field")))
    return failure();
  int64_t tag = getTag();
  if (tag < 0 || tag > 0xFFFF) {
    return emitOpError("tag (") << tag << ") must fit in 16 bits";
  }
  return success();
}

/// Checks that the head and tail types equal those of the resulting cons type, and that the tail type is
/// `!eco.value`.
LogicalResult ConsMakeOp::verify() {
  auto resTy = cast<eco::ConsType>(getResult().getType());
  if (getHead().getType() != resTy.getHead()) {
    return emitOpError("head SSA type ") << getHead().getType()
           << " does not match cons head element type " << resTy.getHead();
  }
  if (getTail().getType() != resTy.getTail()) {
    return emitOpError("tail SSA type ") << getTail().getType()
           << " does not match cons tail element type " << resTy.getTail();
  }
  if (!isa<eco::ValueType>(resTy.getTail())) {
    return emitOpError("cons tail element type must be !eco.value in this phase, got ")
           << resTy.getTail();
  }
  return success();
}

/// Checks that the capture operand types equal the capture types of the resulting closure environment type.
LogicalResult ClosureEnvMakeOp::verify() {
  auto resTy = cast<eco::ClosureEnvType>(getResult().getType());
  SmallVector<Type, 8> actual;
  for (Value c : getCaptures()) actual.push_back(c.getType());
  return verifyAggElements(getOperation(), actual, resTy.getCaptures(), "capture");
}

/// Checks a move of a value-level aggregate to the heap.
///
/// The operand must be a tuple, record, custom or cons value, with no stale bitmap attribute. A closure environment
/// is rejected, because `eco.make.closure` builds closures. A record or custom value must have no more fields than
/// its heap limit, each of a type that can be stored, and its `slot_kinds`, if given, must match them. They are only
/// checked: the lowerings take the kinds from the field types. No other aggregate may carry `slot_kinds`. The
/// `head_kind` and `head_unboxed` of a cons value must agree with its head's type, unless they are left at their
/// defaults. Whether the elements of a tuple or the head of a cons can be stored is not checked, so an `i1` passes
/// there.
LogicalResult ToHeapOp::verify() {
  Type valTy = getValue().getType();
  if (isa<eco::ClosureEnvType>(valTy)) {
    return emitOpError("eco.to_heap rejects !eco.closure_env operands; use "
                       "eco.make.closure to realise heap closures (CGEN_062)");
  }
  // The operand constraint in `Ops.td` already restricts the type to these.
  if (!isa<eco::Tuple2Type, eco::Tuple3Type, eco::RecordType,
           eco::CustomType, eco::ConsType>(valTy)) {
    return emitOpError("operand must be a data aggregate, got ") << valTy;
  }
  if (failed(rejectStaleBitmapAttr(getOperation())))
    return failure();
  const bool isRec = isa<eco::RecordType>(valTy);
  if (isRec || isa<eco::CustomType>(valTy)) {
    ArrayRef<Type> fields = isRec ? cast<eco::RecordType>(valTy).getFields()
                                  : cast<eco::CustomType>(valTy).getFields();
    const uint64_t cap = isRec ? Elm::RECORD_MAX_FIELDS : Elm::CUSTOM_MAX_FIELDS;
    if (fields.size() > cap)
      return emitOpError(isRec ? "record" : "custom") << " aggregate has "
             << fields.size() << " fields; limit is " << cap << " (HEAP_019)";
    // Without `slot_kinds`, checking the derived kinds checks only that every field type is storable.
    SmallVector<int8_t> derived;
    for (Type t : fields) derived.push_back(static_cast<int8_t>(fieldKind(t)));
    auto ks = getSlotKinds();
    return verifySlotKinds(getOperation(), TypeRange(fields),
                           ks ? *ks : ArrayRef<int8_t>(derived), "field");
  }
  if (getSlotKinds())
    return emitOpError("slot_kinds is only meaningful on a record/custom aggregate");
  // A cons's head_kind / head_unboxed, when set, must agree with the head type: the lowering writes
  // head_kind into the header but stores the head by its type, so a disagreement makes the collector skip
  // a reference or trace a raw word. Left at their defaults (0 / false) they are derived from the type.
  if (auto cons = dyn_cast<eco::ConsType>(valTy)) {
    const int64_t k = fieldKind(cons.getHead());
    if (getHeadKind() != 0 && getHeadKind() != k)
      return emitOpError("head_kind = ") << getHeadKind()
             << " does not match head type " << cons.getHead() << " (kind " << k << ")";
    if (getHeadUnboxed() && k == 0)
      return emitOpError("head_unboxed = true but head type ") << cons.getHead()
             << " is boxed (head_kind " << getHeadKind() << ")";
  }
  return success();
}

/// Checks that a load of a heap object into a value-level aggregate produces a tuple, record, custom or cons value. A
/// closure environment is rejected: it is never read from the heap as a whole.
LogicalResult FromHeapOp::verify() {
  Type resTy = getResult().getType();
  if (isa<eco::ClosureEnvType>(resTy)) {
    return emitOpError("eco.from_heap rejects !eco.closure_env results; "
                       "closure environments do not flow through heap "
                       "aggregates (CGEN_063)");
  }
  if (!isa<eco::Tuple2Type, eco::Tuple3Type, eco::RecordType,
           eco::CustomType, eco::ConsType>(resTy)) {
    return emitOpError("result must be a data aggregate, got ") << resTy;
  }
  return success();
}

/// Checks a closure built from a closure environment: fewer captures than `arity`, both within the closure limits,
/// and no `i1` capture, because a Bool must be boxed.
LogicalResult MakeClosureOp::verify() {
  auto envTy = cast<eco::ClosureEnvType>(getEnv().getType());
  int64_t numCaptures = static_cast<int64_t>(envTy.getCaptures().size());
  int64_t arity = getArity();
  if (numCaptures >= arity) {
    return emitOpError("env captures (") << numCaptures
           << ") must be less than arity (" << arity << ")";
  }
  if (numCaptures > kClosureMaxCaptures) {
    return emitOpError("num_captured (") << numCaptures
           << ") exceeds closure capture limit (" << kClosureMaxCaptures << ")";
  }
  if (arity > kClosureMaxArity) {
    return emitOpError("arity (") << arity
           << ") exceeds closure arity limit (" << kClosureMaxArity << ")";
  }
  for (size_t i = 0; i < envTy.getCaptures().size(); ++i) {
    Type ty = envTy.getCaptures()[i];
    if (ty.isInteger(1)) {
      return emitOpError("captured Bool (i1) at index ") << i
             << " violates REP_CLOSURE_001: Bool must be boxed to !eco.value "
                "at closure boundary";
    }
  }
  return success();
}

//===----------------------------------------------------------------------===//
// Custom Assembly Format: CaseOp
//===----------------------------------------------------------------------===//

/// Prints an `eco.case` as
/// `eco.case %scrutinee : type [tag0, tag1, ...] -> (result_type0, ...) {attr-dict} {region0}, {region1}, ...`,
/// with every attribute other than `tags` in the attribute dictionary.
void CaseOp::print(OpAsmPrinter &p) {
  p << " " << getScrutinee() << " : " << getScrutinee().getType() << " [";
  llvm::interleaveComma(getTags(), p);
  p << "]";

  p << " -> (";
  llvm::interleaveComma(getResultTypes(), p);
  p << ")";

  p.printOptionalAttrDict((*this)->getAttrs(), {"tags"});

  for (Region &region : getAlternatives()) {
    p << " ";
    p.printRegion(region, /*printEntryBlockArgs=*/false,
                  /*printBlockTerminators=*/true);
    if (&region != &getAlternatives().back())
      p << ",";
  }
}

/// Parses the form that `CaseOp::print` writes. At least one tag is required, and one region is read per tag. An
/// empty result list `-> ()` parses, and the verifier then rejects it.
ParseResult CaseOp::parse(OpAsmParser &parser, OperationState &result) {
  OpAsmParser::UnresolvedOperand scrutinee;
  Type scrutineeType;
  if (parser.parseOperand(scrutinee) ||
      parser.parseColon() ||
      parser.parseType(scrutineeType))
    return failure();

  SmallVector<int64_t> tags;
  if (parser.parseLSquare())
    return failure();

  int64_t tag;
  if (parser.parseInteger(tag))
    return failure();
  tags.push_back(tag);

  while (succeeded(parser.parseOptionalComma())) {
    if (parser.parseInteger(tag))
      return failure();
    tags.push_back(tag);
  }

  if (parser.parseRSquare())
    return failure();

  result.addAttribute("tags", parser.getBuilder().getDenseI64ArrayAttr(tags));

  SmallVector<Type> resultTypes;
  if (parser.parseArrow() || parser.parseLParen())
    return failure();

  if (failed(parser.parseOptionalRParen())) {
    Type firstType;
    if (parser.parseType(firstType))
      return failure();
    resultTypes.push_back(firstType);

    while (succeeded(parser.parseOptionalComma())) {
      Type nextType;
      if (parser.parseType(nextType))
        return failure();
      resultTypes.push_back(nextType);
    }

    if (parser.parseRParen())
      return failure();
  }

  result.addTypes(resultTypes);

  if (parser.parseOptionalAttrDict(result.attributes))
    return failure();

  for (size_t i = 0; i < tags.size(); ++i) {
    Region *region = result.addRegion();
    if (parser.parseRegion(*region, /*arguments=*/{}, /*argTypes=*/{}))
      return failure();

    if (i < tags.size() - 1) {
      if (parser.parseComma())
        return failure();
    }
  }

  if (parser.resolveOperand(scrutinee, scrutineeType, result.operands))
    return failure();

  return success();
}

//===----------------------------------------------------------------------===//
// Custom Assembly Format: JoinpointOp
//===----------------------------------------------------------------------===//

/// Prints a joinpoint as
/// `eco.joinpoint id(%arg0: type0, ...) result_types [type0, ...] {body} continuation {cont} {attr-dict}`.
/// The argument list is the body's entry block arguments and is left out when there are none, and
/// `result_types` is left out when absent. The body region must not be empty.
void JoinpointOp::print(OpAsmPrinter &p) {
  p << " " << getId();

  Block &bodyEntry = getBody().front();
  if (!bodyEntry.getArguments().empty()) {
    p << "(";
    llvm::interleaveComma(bodyEntry.getArguments(), p, [&](BlockArgument arg) {
      p << arg << ": " << arg.getType();
    });
    p << ")";
  }

  if (auto resultTypes = getJpResultTypes()) {
    p << " result_types [";
    llvm::interleaveComma(*resultTypes, p, [&](Attribute attr) {
      p << cast<TypeAttr>(attr).getValue();
    });
    p << "]";
  }

  p << " ";
  p.printRegion(getBody(), /*printEntryBlockArgs=*/false,
                /*printBlockTerminators=*/true);

  p << " continuation ";
  p.printRegion(getContinuation(), /*printEntryBlockArgs=*/false,
                /*printBlockTerminators=*/true);

  p.printOptionalAttrDict((*this)->getAttrs(), {"id", "jpResultTypes"});
}

/// Parses the form that `JoinpointOp::print` writes, except that `result_types` must list at least one type, while an
/// empty `jpResultTypes` prints as `result_types []`. The arguments become the body's entry block arguments.
ParseResult JoinpointOp::parse(OpAsmParser &parser, OperationState &result) {
  int64_t id;
  if (parser.parseInteger(id))
    return failure();
  result.addAttribute("id", parser.getBuilder().getI64IntegerAttr(id));

  SmallVector<OpAsmParser::Argument> regionArgs;
  if (succeeded(parser.parseOptionalLParen())) {
    do {
      OpAsmParser::Argument arg;
      if (parser.parseArgument(arg) || parser.parseColon() ||
          parser.parseType(arg.type))
        return failure();
      regionArgs.push_back(arg);
    } while (succeeded(parser.parseOptionalComma()));

    if (parser.parseRParen())
      return failure();
  }

  if (succeeded(parser.parseOptionalKeyword("result_types"))) {
    if (parser.parseLSquare())
      return failure();

    SmallVector<Attribute> resultTypeAttrs;
    Type firstType;
    if (parser.parseType(firstType))
      return failure();
    resultTypeAttrs.push_back(TypeAttr::get(firstType));

    while (succeeded(parser.parseOptionalComma())) {
      Type nextType;
      if (parser.parseType(nextType))
        return failure();
      resultTypeAttrs.push_back(TypeAttr::get(nextType));
    }

    if (parser.parseRSquare())
      return failure();

    result.addAttribute("jpResultTypes",
                        parser.getBuilder().getArrayAttr(resultTypeAttrs));
  }

  Region *body = result.addRegion();
  if (parser.parseRegion(*body, regionArgs))
    return failure();

  if (parser.parseKeyword("continuation"))
    return failure();

  Region *continuation = result.addRegion();
  if (parser.parseRegion(*continuation, /*arguments=*/{}, /*argTypes=*/{}))
    return failure();

  if (parser.parseOptionalAttrDict(result.attributes))
    return failure();

  return success();
}

//===----------------------------------------------------------------------===//
// The callback ops of arrays and Strings
//===----------------------------------------------------------------------===//
//
// Each of these ops stands for a call of one kernel function that calls back into Elm, such as `String.map`. The array
// ops stand for functions of `JsArray`, the flat arrays that an Elm `Array` is built from, and not for those of
// `Array`. An op takes the callback as a closure. When the function that the closure runs is known, the op also names
// it as `callee`, with the closure's captured values as `captures`, so that it can be called directly.
//
//===----------------------------------------------------------------------===//

/// Returns whether `t` is the SSA type of a value of slot kind `kind`: `!eco.value` for 0, `i64` for 1, `f64` for 2
/// and `i32` for 3. Returns false for any other kind.
static bool slotKindTypeMatches(int64_t kind, Type t) {
    switch (kind) {
    case 0: return llvm::isa<ValueType>(t);
    case 1: return t.isInteger(64);
    case 2: return t.isF64();
    case 3: return isEcoCharType(t);
    default: return false;
    }
}

/// Checks what the array callback ops share: `elemKind` and `resultKind` are slot kinds, and there are captures only
/// with a callee. `acc` is the accumulator of a fold and null for the other ops. A fold's accumulator must have the
/// result's type and be of `resultKind`; any other op must return `!eco.value`, the new array.
static LogicalResult verifyArrayCallback(Operation *op, int64_t elemKind, int64_t resultKind, bool hasCallee,
                                         size_t numCaptures, Value acc) {
    if (elemKind < 0 || elemKind > 3 || resultKind < 0 || resultKind > 3)
        return op->emitOpError("elem_kind and result_kind must be 0 to 3");
    if (!hasCallee && numCaptures != 0)
        return op->emitOpError("has captures but no callee");
    Type resultType = op->getResult(0).getType();
    if (acc) {
        if (acc.getType() != resultType)
            return op->emitOpError("a fold's result has its accumulator's type");
        if (!slotKindTypeMatches(resultKind, acc.getType()))
            return op->emitOpError("a fold's accumulator is not of result_kind");
    } else if (!llvm::isa<ValueType>(resultType)) {
        return op->emitOpError("returns an array");
    }
    return success();
}

/// Checks an `eco.array.map` as `verifyArrayCallback` describes.
LogicalResult ArrayMapOp::verify() {
    return verifyArrayCallback(*this, getElemKind(), getResultKind(), getCallee().has_value(),
                               getCaptures().size(), Value());
}
/// Checks an `eco.array.indexed_map` as `verifyArrayCallback` describes.
LogicalResult ArrayIndexedMapOp::verify() {
    return verifyArrayCallback(*this, getElemKind(), getResultKind(), getCallee().has_value(),
                               getCaptures().size(), Value());
}
/// Checks an `eco.array.initialize` as `verifyArrayCallback` describes.
LogicalResult ArrayInitializeOp::verify() {
    return verifyArrayCallback(*this, getElemKind(), getResultKind(), getCallee().has_value(),
                               getCaptures().size(), Value());
}
/// Checks an `eco.array.foldl`, with its accumulator, as `verifyArrayCallback` describes.
LogicalResult ArrayFoldlOp::verify() {
    return verifyArrayCallback(*this, getElemKind(), getResultKind(), getCallee().has_value(),
                               getCaptures().size(), getAcc());
}
/// Checks an `eco.array.foldr`, with its accumulator, as `verifyArrayCallback` describes.
LogicalResult ArrayFoldrOp::verify() {
    return verifyArrayCallback(*this, getElemKind(), getResultKind(), getCallee().has_value(),
                               getCaptures().size(), getAcc());
}

/// Checks what the String callback ops and `eco.parser.is_sub_char` share: `resultKind` is a slot kind, and there are
/// captures only with a callee. `acc` is the accumulator of a fold and null for the other ops. A fold's accumulator
/// must have the result's type and be of `resultKind`.
static LogicalResult verifyStringCallback(Operation *op, int64_t resultKind, bool hasCallee,
                                          size_t numCaptures, Value acc) {
    if (resultKind < 0 || resultKind > 3)
        return op->emitOpError("result_kind must be 0 to 3");
    if (!hasCallee && numCaptures != 0)
        return op->emitOpError("has captures but no callee");
    if (acc) {
        if (acc.getType() != op->getResult(0).getType())
            return op->emitOpError("a fold's result has its accumulator's type");
        if (!slotKindTypeMatches(resultKind, acc.getType()))
            return op->emitOpError("a fold's accumulator is not of result_kind");
    }
    return success();
}

/// Checks an `eco.string.foldl`, with its accumulator, as `verifyStringCallback` describes.
LogicalResult StringFoldlOp::verify() {
    return verifyStringCallback(*this, getResultKind(), getCallee().has_value(), getCaptures().size(), getAcc());
}
/// Checks an `eco.string.foldr`, with its accumulator, as `verifyStringCallback` describes.
LogicalResult StringFoldrOp::verify() {
    return verifyStringCallback(*this, getResultKind(), getCallee().has_value(), getCaptures().size(), getAcc());
}
/// Checks an `eco.string.any` as `verifyStringCallback` describes.
LogicalResult StringAnyOp::verify() {
    return verifyStringCallback(*this, getResultKind(), getCallee().has_value(), getCaptures().size(), Value());
}
/// Checks an `eco.string.all` as `verifyStringCallback` describes.
LogicalResult StringAllOp::verify() {
    return verifyStringCallback(*this, getResultKind(), getCallee().has_value(), getCaptures().size(), Value());
}
/// Checks an `eco.string.map` as `verifyStringCallback` describes.
LogicalResult StringMapOp::verify() {
    return verifyStringCallback(*this, getResultKind(), getCallee().has_value(), getCaptures().size(), Value());
}
/// Checks an `eco.string.filter` as `verifyStringCallback` describes.
LogicalResult StringFilterOp::verify() {
    return verifyStringCallback(*this, getResultKind(), getCallee().has_value(), getCaptures().size(), Value());
}
/// Checks an `eco.parser.is_sub_char` as `verifyStringCallback` describes.
LogicalResult ParserIsSubCharOp::verify() {
    return verifyStringCallback(*this, getResultKind(), getCallee().has_value(), getCaptures().size(), Value());
}

//===----------------------------------------------------------------------===//
// eco.span
//===----------------------------------------------------------------------===//
//
// A span is a run of elements inside one heap object, and a cursor is a position in it together with its end. A
// cursor's type names the family of the object and the element the span holds, and only some pairs are legal
// (`spanPairLegal`). Not every `eco.span` op is available for every family, so the verifiers of the `eco.span` ops
// here list the families that they accept.

/// Returns whether an object of the array family or of the chunk family can hold elements of `elem`.
static bool isArraySpanElem(SpanElem elem) {
    return elem == SpanElem::Int || elem == SpanElem::Float || elem == SpanElem::Char ||
           elem == SpanElem::Boxed;
}

/// Returns whether a cursor may be over elements of `elem` in an object of `family`: `u8` in bytes, `int`, `float`,
/// `char` or `boxed` in an array or a chunk backing, and `u8` or `u16` in a String.
static bool spanPairLegal(SpanFamily family, SpanElem elem) {
    switch (family) {
    case SpanFamily::Bytes: return elem == SpanElem::U8;
    case SpanFamily::Array: return isArraySpanElem(elem);
    case SpanFamily::String: return elem == SpanElem::U8 || elem == SpanElem::U16;
    case SpanFamily::Chunk: return isArraySpanElem(elem);
    }
}

/// Checks that each cursor among the operands and results of `op` is over a legal pair of family and element.
static LogicalResult verifySpanCursors(Operation *op) {
    auto check = [&](Type t) -> LogicalResult {
        auto c = llvm::dyn_cast<SpanCursorType>(t);
        if (!c || spanPairLegal(c.getFamily(), c.getElem()))
            return success();
        return op->emitOpError("has a cursor over ")
               << stringifySpanElem(c.getElem()) << " in the " << stringifySpanFamily(c.getFamily())
               << " family, which is not a legal pair (bytes: u8; array: int, float, char, boxed; "
                  "string: u8, u16; chunk: int, float, char, boxed; SPAN_001)";
    };
    for (Type t : op->getOperandTypes())
        if (failed(check(t)))
            return failure();
    for (Type t : op->getResultTypes())
        if (failed(check(t)))
            return failure();
    return success();
}

/// Checks that the cursors of `op` are over legal pairs and that the family of `cursorType` is one of `families`,
/// those the op is available for. `cursorType` must be a cursor type.
static LogicalResult verifySpanOp(Operation *op, Type cursorType,
                                  std::initializer_list<SpanFamily> families) {
    if (failed(verifySpanCursors(op)))
        return failure();
    auto c = llvm::cast<SpanCursorType>(cursorType);
    for (SpanFamily f : families)
        if (c.getFamily() == f)
            return success();
    return op->emitOpError("is not available for the ")
           << stringifySpanFamily(c.getFamily()) << " family yet (design_docs/span-fusion.md §3.3a)";
}

/// Returns whether `t` is the SSA type that carries an element of `elem`: `i64` for `u8`, `u16` and `int`, `f64` for
/// `float`, `i32` for `char`, and `!eco.value` for `boxed`.
static bool spanElemTypeMatches(SpanElem elem, Type t) {
    switch (elem) {
    case SpanElem::U8:
    case SpanElem::U16:
    case SpanElem::Int: return t.isInteger(64);
    case SpanElem::Float: return t.isF64();
    case SpanElem::Char: return isEcoCharType(t);
    case SpanElem::Boxed: return llvm::isa<ValueType>(t);
    default: return false;
    }
}

/// Checks that `valueType` is the SSA type that carries an element of `cursorType`, which must be a cursor type.
static LogicalResult verifySpanValue(Operation *op, Type cursorType, Type valueType) {
    auto elem = llvm::cast<SpanCursorType>(cursorType).getElem();
    if (spanElemTypeMatches(elem, valueType))
        return success();
    return op->emitOpError("carries a ")
           << stringifySpanElem(elem) << " element as " << valueType
           << "; it must be i64 (u8, int), f64 (float), i32 (char) or !eco.value (boxed)";
}

/// Returns whether `scalar` is wider than one byte, and so needs a byte order.
static bool spanScalarIsMultiByte(SpanScalar scalar) {
    return scalar != SpanScalar::I8;
}

/// Returns whether `scalar` is a floating-point number, which is carried as `f64`.
static bool spanScalarIsFloat(SpanScalar scalar) {
    return scalar == SpanScalar::F32 || scalar == SpanScalar::F64;
}

/// Checks what `eco.span.read_scalar` and `eco.span.write_scalar` share: `endian` is present exactly when the scalar
/// is wider than one byte, and `valueType` is `f64` for a floating-point scalar and `i64` for an integer.
static LogicalResult verifySpanScalar(Operation *op, SpanScalar scalar,
                                      std::optional<SpanEndian> endian, Type valueType) {
    if (spanScalarIsMultiByte(scalar) != endian.has_value())
        return op->emitOpError("takes a byte order exactly when the scalar is wider than "
                               "one byte; ")
               << stringifySpanScalar(scalar)
               << (endian ? " must not have one" : " needs one");
    bool isFloat = spanScalarIsFloat(scalar);
    if (isFloat ? !valueType.isF64() : !valueType.isInteger(64))
        return op->emitOpError("carries scalar ")
               << stringifySpanScalar(scalar) << " as " << (isFloat ? "f64" : "i64")
               << ", not " << valueType;
    return success();
}

/// The family of Bytes objects.
constexpr SpanFamily kBytes = SpanFamily::Bytes;
/// The family of `JsArray` arrays, the flat arrays that an Elm `Array` is built from.
constexpr SpanFamily kArray = SpanFamily::Array;
/// The family of flat Strings and rope leaves.
constexpr SpanFamily kString = SpanFamily::String;
/// The family of chunk backings, the objects that hold the elements of chunked lists.
constexpr SpanFamily kChunk = SpanFamily::Chunk;

/// Checks that an `eco.span.alloc` makes a cursor over a legal pair. Every family is accepted.
LogicalResult SpanAllocOp::verify() { return verifySpanOp(*this, getCursor().getType(), {kBytes, kArray, kString, kChunk}); }
/// Checks that an `eco.span.cursor` makes a cursor over a legal pair. Every family is accepted.
LogicalResult SpanCursorOp::verify() { return verifySpanOp(*this, getCursor().getType(), {kBytes, kArray, kString, kChunk}); }
/// Checks that an `eco.span.length`, which has no cursor, names a family it is available for. All four are.
LogicalResult SpanLengthOp::verify() {
    if (getFamily() == kBytes || getFamily() == kArray || getFamily() == kString || getFamily() == kChunk)
        return success();
    return emitOpError("is not available for the ")
           << stringifySpanFamily(getFamily()) << " family yet (design_docs/span-fusion.md §3.3a)";
}
/// Checks that an `eco.span.advance` moves a cursor over bytes, an array or a String.
LogicalResult SpanAdvanceOp::verify() { return verifySpanOp(*this, getCursor().getType(), {kBytes, kArray, kString}); }
/// Checks that an `eco.span.require` tests a cursor over bytes, an array or a String.
LogicalResult SpanRequireOp::verify() { return verifySpanOp(*this, getCursor().getType(), {kBytes, kArray, kString}); }
/// Checks that an `eco.span.read` is on bytes, an array or a String, and that its value has the type of an element.
LogicalResult SpanReadOp::verify() {
    if (failed(verifySpanOp(*this, getCursor().getType(), {kBytes, kArray, kString})))
        return failure();
    return verifySpanValue(*this, getCursor().getType(), getValue().getType());
}
/// Checks that an `eco.span.write` is on bytes, an array or a String, and that its value has the type of an element.
LogicalResult SpanWriteOp::verify() {
    if (failed(verifySpanOp(*this, getCursor().getType(), {kBytes, kArray, kString})))
        return failure();
    return verifySpanValue(*this, getCursor().getType(), getValue().getType());
}
/// Checks that an `eco.span.load` is on an array or a chunk backing, and that its value has the type of an element.
LogicalResult SpanLoadOp::verify() {
    if (failed(verifySpanOp(*this, getCursor().getType(), {kArray, kChunk})))
        return failure();
    return verifySpanValue(*this, getCursor().getType(), getValue().getType());
}
/// Checks that an `eco.span.store` is on an array or a chunk backing, and that its value has the type of an element.
LogicalResult SpanStoreOp::verify() {
    if (failed(verifySpanOp(*this, getCursor().getType(), {kArray, kChunk})))
        return failure();
    return verifySpanValue(*this, getCursor().getType(), getValue().getType());
}
/// Checks that an `eco.span.fill` is on an array, and that its value has the type of an element.
LogicalResult SpanFillOp::verify() {
    if (failed(verifySpanOp(*this, getCursor().getType(), {kArray})))
        return failure();
    return verifySpanValue(*this, getCursor().getType(), getValue().getType());
}
/// Checks that an `eco.span.copy` is on bytes, an array or a String, and that both cursors have the same type.
LogicalResult SpanCopyOp::verify() {
    if (failed(verifySpanOp(*this, getDstCursor().getType(), {kBytes, kArray, kString})))
        return failure();
    if (getDstCursor().getType() != getSrcCursor().getType())
        return emitOpError("copies between cursors of different families or elements");
    return success();
}
/// Checks that an `eco.span.extract` is on bytes, an array or a String.
LogicalResult SpanExtractOp::verify() { return verifySpanOp(*this, getCursor().getType(), {kBytes, kArray, kString}); }
/// Checks that the cursor of an `eco.span.finish` is over a legal pair. Every family is accepted.
LogicalResult SpanFinishOp::verify() { return verifySpanOp(*this, getCursor().getType(), {kBytes, kArray, kString, kChunk}); }
/// Checks that an `eco.span.cursor_offsets` is on bytes or a String.
LogicalResult SpanCursorOffsetsOp::verify() { return verifySpanOp(*this, getCursor().getType(), {kBytes, kString}); }
/// Checks that an `eco.span.cursor_rebase` is on bytes or a String.
LogicalResult SpanCursorRebaseOp::verify() { return verifySpanOp(*this, getCursor().getType(), {kBytes, kString}); }
/// Checks that an `eco.span.view` is on a String.
LogicalResult SpanViewOp::verify() { return verifySpanOp(*this, getCursor().getType(), {kString}); }
/// Checks that an `eco.span.read_char` is on a String.
LogicalResult SpanReadCharOp::verify() { return verifySpanOp(*this, getCursor().getType(), {kString}); }
/// Checks that an `eco.span.read_char_back` is on a String.
LogicalResult SpanReadCharBackOp::verify() { return verifySpanOp(*this, getCursor().getType(), {kString}); }
/// Checks that an `eco.span.write_char` is on a String.
LogicalResult SpanWriteCharOp::verify() { return verifySpanOp(*this, getCursor().getType(), {kString}); }
/// Checks that the cursors of an `eco.string.utf8_encode` are over legal pairs, but not that they are `u8` cursors.
LogicalResult StringUtf8EncodeOp::verify() { return verifySpanCursors(*this); }
/// Checks that the cursors of an `eco.string.utf8_decode` are over legal pairs, but not that they are `u8` cursors.
LogicalResult StringUtf8DecodeOp::verify() { return verifySpanCursors(*this); }
/// Checks that the cursors of an `eco.bytes.encoder_write` are over legal pairs, but not that they are `u8` cursors.
LogicalResult BytesEncoderWriteOp::verify() { return verifySpanCursors(*this); }

/// Checks that an `eco.span.read_scalar` is on bytes, and has a byte order and a value type that fit its scalar.
LogicalResult SpanReadScalarOp::verify() {
    if (failed(verifySpanOp(*this, getCursor().getType(), {kBytes})))
        return failure();
    return verifySpanScalar(*this, getScalar(), getEndian(), getValue().getType());
}

/// Checks that an `eco.span.write_scalar` is on bytes, writes a scalar wider than one byte, and has a byte order and
/// a value type that fit it. A single byte is written by `eco.span.write`.
LogicalResult SpanWriteScalarOp::verify() {
    if (failed(verifySpanOp(*this, getCursor().getType(), {kBytes})))
        return failure();
    if (!spanScalarIsMultiByte(getScalar()))
        return emitOpError("cannot write a one-byte scalar; use eco.span.write");
    return verifySpanScalar(*this, getScalar(), getEndian(), getValue().getType());
}

/// Appends the memory effects of an `eco.span.load` to `effects`: none when it is marked `published`, which says that
/// the object can no longer change, and otherwise a read. MLIR may merge equal loads without effects and erase unused
/// ones.
void SpanLoadOp::getEffects(
    SmallVectorImpl<SideEffects::EffectInstance<MemoryEffects::Effect>> &effects) {
    if (!getPublished())
        effects.emplace_back(MemoryEffects::Read::get());
}
/// Appends the memory effects of an `eco.span.length` to `effects`: none when it is marked `published`, and otherwise
/// a read.
void SpanLengthOp::getEffects(
    SmallVectorImpl<SideEffects::EffectInstance<MemoryEffects::Effect>> &effects) {
    if (!getPublished())
        effects.emplace_back(MemoryEffects::Read::get());
}
/// Appends the memory effects of an `eco.span.cursor` to `effects`: none when it is marked `published`, and otherwise
/// a read.
void SpanCursorOp::getEffects(
    SmallVectorImpl<SideEffects::EffectInstance<MemoryEffects::Effect>> &effects) {
    if (!getPublished())
        effects.emplace_back(MemoryEffects::Read::get());
}

//===----------------------------------------------------------------------===//
// Auto-generated Definitions
//===----------------------------------------------------------------------===//

// The functions of the enumerations that `EcoDialect.h` declares.
#include "eco/EcoEnums.cpp.inc"

#define GET_OP_CLASSES
#include "eco/EcoOps.cpp.inc"

//===----------------------------------------------------------------------===//
// The callback ops of lists
//===----------------------------------------------------------------------===//
//
// These are like the callback ops of arrays and Strings, for the functions of `List`.

/// Checks what the list callback ops share: `inKinds` has `nInputs` entries, it and `resultKind` hold slot kinds, and
/// there are captures only with a callee.
///
/// `nInputs` is the number of input lists, except for `eco.list.sort_with`, which has one list and gives the kinds of
/// its comparator's two parameters. The types of the accumulator and the result are not compared with `resultKind`.
static LogicalResult verifyListCallback(Operation *op, ArrayRef<int64_t> inKinds, int64_t resultKind,
                                        size_t nInputs, bool hasCallee, size_t nCaptures) {
    if (inKinds.size() != nInputs)
        return op->emitOpError("in_kinds has ") << inKinds.size() << " entries for " << nInputs << " lists";
    for (int64_t k : inKinds)
        if (k < 0 || k > 3)
            return op->emitOpError("in_kinds entries must be slot kinds (0..3), got ") << k;
    if (resultKind < 0 || resultKind > 3)
        return op->emitOpError("result_kind must be a slot kind (0..3), got ") << resultKind;
    if (!hasCallee && nCaptures != 0)
        return op->emitOpError("captures require a callee");
    return success();
}

/// Defines `OpT::verify`, which checks the op as `verifyListCallback` describes, with `N` entries expected in
/// `in_kinds`.
#define ECO_LIST_CALLBACK_VERIFY(OpT, N)                                                                      \
    LogicalResult OpT::verify() {                                                                             \
        return verifyListCallback(*this, getInKinds(), getResultKind(), N, getCallee().has_value(),           \
                                  getCaptures().size());                                                     \
    }
ECO_LIST_CALLBACK_VERIFY(ListMapOp, 1)
ECO_LIST_CALLBACK_VERIFY(ListMap2Op, 2)
ECO_LIST_CALLBACK_VERIFY(ListMap3Op, 3)
ECO_LIST_CALLBACK_VERIFY(ListMap4Op, 4)
ECO_LIST_CALLBACK_VERIFY(ListMap5Op, 5)
ECO_LIST_CALLBACK_VERIFY(ListIndexedMapOp, 1)
ECO_LIST_CALLBACK_VERIFY(ListFilterOp, 1)
ECO_LIST_CALLBACK_VERIFY(ListFoldlOp, 1)
ECO_LIST_CALLBACK_VERIFY(ListFoldrOp, 1)
ECO_LIST_CALLBACK_VERIFY(ListAnyOp, 1)
ECO_LIST_CALLBACK_VERIFY(ListAllOp, 1)
ECO_LIST_CALLBACK_VERIFY(ListSortWithOp, 2)
#undef ECO_LIST_CALLBACK_VERIFY

/// Checks an `eco.list.filter_map`: what `verifyListCallback` checks for one input list, and its two regions.
///
/// Each region must take one `!eco.value`, the callback's result, and end in an `eco.list.unwrap_yield`. `is_just`
/// must yield an `i1`. `payload` must yield a value whose slot kind is `result_kind`, where any type that is not
/// `i64`, `f64` or `i32` counts as boxed.
LogicalResult ListFilterMapOp::verify() {
    if (failed(verifyListCallback(*this, getInKinds(), getResultKind(), 1, getCallee().has_value(),
                                  getCaptures().size())))
        return failure();
    auto yieldOf = [&](Region &r, StringRef what) -> FailureOr<Type> {
        Block &blk = r.front();
        if (blk.getNumArguments() != 1 || !isa<eco::ValueType>(blk.getArgument(0).getType()))
            return emitOpError("the ") << what << " region must take one !eco.value", failure();
        auto y = dyn_cast<ListUnwrapYieldOp>(blk.getTerminator());
        if (!y)
            return emitOpError("the ") << what << " region must end in eco.list.unwrap_yield", failure();
        return y.getValue().getType();
    };
    auto j = yieldOf(getIsJust(), "is_just");
    auto p = yieldOf(getPayload(), "payload");
    if (failed(j) || failed(p))
        return failure();
    if (!j->isInteger(1))
        return emitOpError("is_just must yield an i1");
    Type pt = *p;
    int64_t k = pt.isInteger(64) ? 1 : pt.isF64() ? 2 : isEcoCharType(pt) ? 3 : 0;
    if (k != getResultKind())
        return emitOpError("payload type ") << pt << " is not of result_kind " << getResultKind();
    return success();
}


//===----------------------------------------------------------------------===//
// Type descriptors and the ops that name them
//===----------------------------------------------------------------------===//
//
// An `eco.type_desc` describes one Elm type of the program. It refers to other types by the symbols of their
// descriptors.

/// Returns whether `op` is in a module that holds one fragment of a program (`kProgramFragmentAttrName`).
static bool inProgramFragment(Operation *op) {
    Operation *table = SymbolTable::getNearestSymbolTable(op);
    return table && table->hasAttr(eco::kProgramFragmentAttrName);
}

/// Checks that `sym` names an `eco.type_desc`. If it does not, reports an error on `op` in which `what` names the
/// reference. A null `sym` passes. So does a symbol that the module does not define when the module is one fragment
/// of a program, because another fragment may define it.
static LogicalResult verifyTypeDescRef(Operation *op, FlatSymbolRefAttr sym, SymbolTableCollection &symbolTable,
                                       StringRef what) {
    if (!sym) return success();
    Operation *target = symbolTable.lookupNearestSymbolFrom(op, sym.getAttr());
    if (!target) {
        if (inProgramFragment(op)) return success();
        return op->emitOpError(what) << " names undefined type descriptor '" << sym.getValue() << "'";
    }
    if (!isa<TypeDescOp>(target))
        return op->emitOpError(what) << " '" << sym.getValue() << "' is not an eco.type_desc";
    return success();
}

/// Checks each element of `syms` as `verifyTypeDescRef` does. A null `syms` passes, and so does an element that is
/// not a flat symbol reference, which the attribute's declared type must exclude.
static LogicalResult verifyTypeDescRefs(Operation *op, ArrayAttr syms, SymbolTableCollection &symbolTable,
                                        StringRef what) {
    if (!syms) return success();
    for (Attribute a : syms)
        if (failed(verifyTypeDescRef(op, dyn_cast<FlatSymbolRefAttr>(a), symbolTable, what))) return failure();
    return success();
}

/// Returns the symbol name of the descriptor whose key is (`a`, `b`): `__eco_type_`, then each number as at least 13
/// lowercase hex digits, joined by `_`.
static std::string typeDescSymbol(uint64_t a, uint64_t b) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "__eco_type_%013llx_%013llx", static_cast<unsigned long long>(a),
                  static_cast<unsigned long long>(b));
    return buf;
}

/// Checks that `list` is an array of `[name, @type]` pairs, the form of a record's or a constructor's fields. `what`
/// names the list in diagnostics. That the symbols name descriptors is not checked here.
static LogicalResult verifyNamedFields(Operation *op, Attribute list, StringRef what) {
    auto arr = dyn_cast<ArrayAttr>(list);
    if (!arr) return op->emitOpError(what) << " must be an array";
    for (Attribute e : arr) {
        auto pair = dyn_cast<ArrayAttr>(e);
        if (!pair || pair.size() != 2 || !isa<StringAttr>(pair[0]) || !isa<FlatSymbolRefAttr>(pair[1]))
            return op->emitOpError(what) << " entries must be [name, @type]";
    }
    return success();
}

/// Checks an `eco.type_desc`: its key is two numbers below 2^52, its symbol is the one made from the key, and its
/// kind, builtin number and flags are known ones. It must have each attribute that its kind needs and none that its
/// kind does not use. Only `type_name` and `type_args` are optional where they are allowed. That its symbols name
/// descriptors is checked in `verifySymbolUses`.
///
/// The contents of some of these attributes are checked too:
///
/// - `prim` is at most 5, `constraint` at most 1 and `null_word` at most 4095;
/// - `elems` has at least two entries, and `args` at least one;
/// - `fields` is an array of `[name, @type]` pairs, and `name_order` is a permutation of its indices;
/// - each entry of `ctors` is `[tag, name, bare, fields]`, with `fields` as above. The tags are 32-bit values in
///   strictly ascending order. `bare` is 0 or 1, and 1 only in a Tagged type, on a constructor of one field. A Wrapper
///   has exactly one constructor, of exactly one field.
///
/// The kinds are the values of `EcoTypeKind`: 0 Primitive, 1 List, 2 Tuple, 3 Record, 4 Custom, 5 Function, 6
/// Polymorphic, 7 Wrapper, 8 Nullable, 9 Tagged.
LogicalResult TypeDescOp::verify() {
    ArrayRef<int64_t> key = getKey();
    if (key.size() != 2) return emitOpError("key must have two lanes");
    for (int64_t k : key)
        if (k < 0 || k >= (int64_t(1) << 52)) return emitOpError("key lanes must be in [0, 2^52)");
    std::string expected = typeDescSymbol(uint64_t(key[0]), uint64_t(key[1]));
    if (getSymName() != expected)
        return emitOpError("symbol must be '@") << expected << "', the name of its key";
    uint32_t kind = getKind();
    if (kind > 9) return emitOpError("kind ") << kind << " is not an EcoTypeKind (0-9)";
    if (getBuiltin() > 10) return emitOpError("builtin must be an EcoBuiltin (0-10)");
    if (getFlags() & ~3) return emitOpError("flags may only hold kTypeOpaque (1) and kTypeFunctionBearing (2)");

    bool customFamily = kind == 4 || kind == 7 || kind == 8 || kind == 9;
    // Each optional attribute with the kinds that take it; every other kind must not carry it.
    struct Use {
        StringRef name;
        bool present;
        bool allowed;
    };
    Use uses[] = {
        {"type_name", bool(getTypeNameAttr()), customFamily},
        {"type_args", bool(getTypeArgsAttr()), customFamily},
        {"prim", bool(getPrimAttr()), kind == 0},
        {"constraint", bool(getConstraintAttr()), kind == 6},
        {"elem", bool(getElemAttr()), kind == 1},
        {"elems", bool(getElemsAttr()), kind == 2},
        {"fields", bool(getFieldsAttr()), kind == 3},
        {"name_order", bool(getNameOrderAttr()), kind == 3},
        {"ctors", bool(getCtorsAttr()), kind == 4 || kind == 7 || kind == 9},
        {"args", bool(getArgsAttr()), kind == 5},
        {"ret", bool(getRetAttr()), kind == 5},
        {"field", bool(getFieldAttr()), kind == 8},
        {"null_name", bool(getNullNameAttr()), kind == 8},
        {"value_name", bool(getValueNameAttr()), kind == 8},
        {"null_word", bool(getNullWordAttr()), kind == 8},
    };
    for (const Use &u : uses) {
        if (u.present && !u.allowed) return emitOpError("'") << u.name << "' is not used by kind " << kind;
        if (!u.present && u.allowed && u.name != "type_name" && u.name != "type_args")
            return emitOpError("kind ") << kind << " needs '" << u.name << "'";
    }

    switch (kind) {
    case 0:
        if (*getPrim() > 5) return emitOpError("prim must be an EcoPrimKind (0-5)");
        break;
    case 6:
        if (*getConstraint() > 1)
            return emitOpError("constraint must be an EcoConstraintKind (0-1)");
        break;
    case 2:
        if (getElemsAttr().size() < 2) return emitOpError("a tuple needs at least two elems");
        break;
    case 3: {
        if (failed(verifyNamedFields(*this, getFieldsAttr(), "fields"))) return failure();
        ArrayRef<int32_t> order = getNameOrder().value();
        size_t n = getFieldsAttr().size();
        if (order.size() != n) return emitOpError("name_order must have one entry per field");
        std::vector<bool> seen(n, false);
        for (int32_t i : order) {
            if (i < 0 || size_t(i) >= n || seen[size_t(i)])
                return emitOpError("name_order must be a permutation of the field slots");
            seen[size_t(i)] = true;
        }
        break;
    }
    case 4:
    case 7:
    case 9: {
        ArrayAttr ctors = getCtorsAttr();
        if (kind == 7 && ctors.size() != 1) return emitOpError("a Wrapper has exactly one constructor");
        int64_t prevTag = -1;
        for (Attribute c : ctors) {
            auto e = dyn_cast<ArrayAttr>(c);
            if (!e || e.size() != 4 || !isa<IntegerAttr>(e[0]) || !isa<StringAttr>(e[1]) || !isa<IntegerAttr>(e[2]))
                return emitOpError("ctors entries must be [tag, name, bare, fields]");
            int64_t tag = cast<IntegerAttr>(e[0]).getInt();
            if (tag <= prevTag || tag > int64_t(0xFFFFFFFF))
                return emitOpError("constructor tags must be strictly ascending 32-bit values");
            prevTag = tag;
            if (failed(verifyNamedFields(*this, e[3], "constructor fields"))) return failure();
            size_t nf = cast<ArrayAttr>(e[3]).size();
            int64_t bare = cast<IntegerAttr>(e[2]).getInt();
            if (bare != 0 && bare != 1) return emitOpError("a constructor's bare flag must be 0 or 1");
            if (bare && (kind != 9 || nf != 1))
                return emitOpError("only a Tagged type's constructor of one field may be bare");
            if (kind == 7 && nf != 1) return emitOpError("a Wrapper's constructor has exactly one field");
        }
        break;
    }
    case 5:
        if (getArgsAttr().empty()) return emitOpError("a function type needs at least one argument");
        break;
    case 8:
        if (*getNullWord() > 4095)
            return emitOpError("null_word must be bit 0 null-cons, bits 1-10 the index and bit 11 the declaration "
                               "order (HEAP_085)");
        break;
    default:
        break;
    }
    return success();
}

/// Checks that every type the descriptor refers to is an `eco.type_desc`.
LogicalResult TypeDescOp::verifySymbolUses(SymbolTableCollection &symbolTable) {
    Operation *op = *this;
    if (failed(verifyTypeDescRefs(op, getTypeArgsAttr(), symbolTable, "type_args")) ||
        failed(verifyTypeDescRef(op, getElemAttr(), symbolTable, "elem")) ||
        failed(verifyTypeDescRefs(op, getElemsAttr(), symbolTable, "elems")) ||
        failed(verifyTypeDescRefs(op, getArgsAttr(), symbolTable, "args")) ||
        failed(verifyTypeDescRef(op, getRetAttr(), symbolTable, "ret")) ||
        failed(verifyTypeDescRef(op, getFieldAttr(), symbolTable, "field")))
        return failure();
    auto namedFields = [&](Attribute list) -> LogicalResult {
        for (Attribute e : cast<ArrayAttr>(list))
            if (failed(verifyTypeDescRef(op, cast<FlatSymbolRefAttr>(cast<ArrayAttr>(e)[1]), symbolTable, "field type")))
                return failure();
        return success();
    };
    if (ArrayAttr fields = getFieldsAttr(); fields && failed(namedFields(fields))) return failure();
    if (ArrayAttr ctors = getCtorsAttr())
        for (Attribute c : ctors)
            if (failed(namedFields(cast<ArrayAttr>(c)[3]))) return failure();
    return success();
}

/// Checks that `desc` names an `eco.type_desc`.
LogicalResult TypeIdOp::verifySymbolUses(SymbolTableCollection &symbolTable) {
    return verifyTypeDescRef(*this, getDescAttr(), symbolTable, "desc");
}

/// Checks an `eco.dbg`: it gives its operands' types by at most one of `arg_type_ids` and `arg_types`, and
/// `arg_types` has one entry per operand. The length of `arg_type_ids` is not checked.
LogicalResult DbgOp::verify() {
    if (getArgTypeIdsAttr() && getArgTypesAttr())
        return emitOpError("carries both arg_type_ids and arg_types");
    if (ArrayAttr types = getArgTypesAttr(); types && types.size() != getArgs().size())
        return emitOpError("arg_types has ") << types.size() << " entries for " << getArgs().size() << " operands";
    return success();
}

/// Checks that each entry of `arg_types` names an `eco.type_desc`.
LogicalResult DbgOp::verifySymbolUses(SymbolTableCollection &symbolTable) {
    return verifyTypeDescRefs(*this, getArgTypesAttr(), symbolTable, "arg_types entry");
}

/// Checks that the discardable attribute `type`, when present, is a symbol that names an `eco.type_desc`.
LogicalResult ValueEqOp::verifySymbolUses(SymbolTableCollection &symbolTable) {
    Attribute a = (*this)->getDiscardableAttr("type");
    if (!a) return success();
    auto sym = dyn_cast<FlatSymbolRefAttr>(a);
    if (!sym) return emitOpError("type must be a symbol naming an eco.type_desc");
    return verifyTypeDescRef(*this, sym, symbolTable, "type");
}

/// Checks that the module does not also hold `eco.type_desc` ops. A module describes its types either by one table or
/// by descriptors, never by both.
LogicalResult TypeTableOp::verify() {
    auto module = (*this)->getParentOfType<ModuleOp>();
    if (module && !module.getOps<TypeDescOp>().empty())
        return emitOpError("a module holds either an eco.type_table or eco.type_desc ops, not both");
    return success();
}
