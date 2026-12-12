//===- JvmFunction.h - Lowering one eco function to a JVM method ------------===//
//
// Internal to the JVM lowering (plans/jvm-backend-05-lowering.md, module pass
// 2). A FunctionLowerer turns one func.func into one static method:
//
//   * every SSA value (op result, block argument) lives in a local of its JVM
//     type (D6); the CodeBuilder initialises all locals at entry, so every
//     branch target has the same frame. Values whose live ranges do not
//     overlap share a local (allocateLocals: a linear scan over the emission
//     order, with loop-carried ranges extended to the loop's end), which keeps
//     slot indices below 256 and the prologue short in very large functions.
//     A local is reused only by a value of the same JVM type, and a local
//     holds one value at a time, so the uniform frame stays valid;
//   * the arguments of a wide function (over 255 parameter slots, passed as one
//     Object[]) are read from that array at each use;
//   * ops are emitted in order: load operands, compute, store the result;
//   * two cheap code-size measures keep large functions under the JVM's 64 KB
//     method limit: constants (arith.constant, eco.constant,
//     eco.constant.null_cons, eco.string_literal) get no local and are
//     re-emitted at each use (rematerialised; they are pure and interned, so
//     identity is unchanged), and a value with exactly one use, by the next
//     emitting op of the same block, which pushes it as its first stack
//     action, stays on the operand stack instead of going through a local
//     ("forwarded"). Neither crosses a label or branch. A projection with one
//     use in the same block is emitted at that use ("sunk"): it is pure, its
//     container is an SSA value whose local is not written again before the
//     use, and the use runs once, so evaluating it later is unobservable;
//   * region ops (eco.case, scf.while, scf.for, scf.if, eco.joinpoint) are
//     lowered in place with labels; their terminators (eco.yield,
//     scf.condition, scf.yield) store into the locals of the values they
//     define and branch. eco.jump stores its operands into the joinpoint
//     body's arguments (a parallel move) and branches to the body; eco.return
//     directly in a joinpoint region branches past the joinpoint, as the
//     native lowering does (EcoToLLVMControlFlow.cpp).
//
// The op groups live in JvmOpsScalar.cpp (constants, arithmetic, comparisons),
// JvmOpsHeap.cpp (objects, boxing, strings, lists, debug) and
// JvmOpsCall.cpp (calls and closures); control flow in JvmFunction.cpp.
//
// Any op, type or attribute the lowering does not support is an error naming
// the op and the function; nothing is skipped.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JVM_JVMFUNCTION_H
#define ECO_JVM_JVMFUNCTION_H

#include "CodeBuilder.h"
#include "JvmSymbols.h"
#include "JvmTypes.h"

#include "mlir/IR/Operation.h"
#include "mlir/IR/Value.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLFunctionalExtras.h"

#include <optional>
#include <string>
#include <vector>

namespace eco::jvm {

/**
 * Lowers one defined function into a static method of a class.
 */
class FunctionLowerer {
public:
    // A lowerer for `fn` (an entry of `syms`) into `cw`.
    FunctionLowerer(const SymbolMap &syms, ClassWriter &cw, const FuncSym &fn);

    // Lowers the body and adds the method to the class. Returns "" on success, else the first
    // error, naming the function.
    std::string run();

    // Bytes of bytecode of the finished method (0 before run succeeds).
    u32 codeLength() const { return code_length; }

private:
    // ----- Values -----
    // The kind of v's type; records an error (and returns Ref) for an unsupported type.
    SsaKind kindOf(mlir::Value v, mlir::Operation *where);
    // The local of v, created on first use.
    Local local(mlir::Value v);
    // Makes v use local `l` (aliasing; the kinds must agree).
    void bindLocal(mlir::Value v, Local l);
    // Pushes v.
    void push(mlir::Value v);
    // Pops the top of the stack into v's local.
    void pop(mlir::Value v);
    // True when `op` is a constant the lowering re-emits at each use instead of storing.
    static bool isRemat(mlir::Operation *op);
    // Pushes the value of the rematerialised constant `op`.
    void emitConstant(mlir::Operation *op);
    // True for the projections (eco.project.*), which are pure and may be sunk to their use.
    static bool isProjection(mlir::Operation *op);
    // Pushes the value of projection `op` (JvmOpsHeap.cpp).
    bool emitProjection(mlir::Operation *op);
    // Computes the ops of `block` that are sunk to their use and the values that are forwarded on
    // the operand stack.
    void computeForwarding(mlir::Block &block);
    // Assigns a local to every value that needs one, sharing locals between values whose live
    // ranges do not overlap (linear scan over the emission order).
    void allocateLocals(mlir::Block &entry);
    // Pushes v boxed (D4 heap form).
    void pushBoxed(mlir::Value v);
    // Boxes the top of the stack, which has kind k.
    void box(SsaKind k);
    // Unboxes the Object on top of the stack to kind k.
    void unbox(SsaKind k);
    // Pushes a new Object[] holding `vals` boxed.
    void pushObjectArray(mlir::ValueRange vals);
    // invokestatic of an eco/runtime/Rt helper.
    void callRt(const char *name, const char *desc);

    // ----- Errors -----
    // Records the first error ("<msg>" about `op`), returns false.
    bool fail(mlir::Operation *op, const std::string &msg);
    // "unsupported op ..." for `op`.
    bool unsupported(mlir::Operation *op);

    // ----- Structure (JvmFunction.cpp) -----
    // Lowers the ops of `block` except its terminator, which is returned in `term`.
    bool lowerBlock(mlir::Block &block, mlir::Operation *&term);
    // Lowers one non-terminator op.
    bool lowerOp(mlir::Operation *op);
    bool lowerReturn(mlir::Operation *op);
    bool lowerCase(mlir::Operation *op);
    bool lowerWhile(mlir::Operation *op);
    bool lowerFor(mlir::Operation *op);
    bool lowerIf(mlir::Operation *op);
    bool lowerJoinpoint(mlir::Operation *op);
    bool lowerJump(mlir::Operation *op);
    // Lowers a terminator that leaves its region by a jump rather than by yielding to the parent:
    // eco.crash, eco.jump, and eco.return / func.return (a function return, or, directly in a
    // joinpoint region, the exit of that joinpoint, as the native lowering decides). Sets `handled`
    // false for any other terminator. (The verifier lets eco.jump and eco.return stand only in
    // function and joinpoint regions: a case alternative must end in eco.yield.)
    bool lowerLeavingTerminator(mlir::Operation *term, bool &handled);
    // Stores `vals` into the locals of `dests` (yield-style), checking counts and kinds.
    bool storeYield(mlir::Operation *term, mlir::ValueRange vals, mlir::ValueRange dests);
    // As storeYield, but as one parallel move: every value is pushed before any destination is
    // written, so a value may be one of the destinations (eco.jump, scf.for's scf.yield).
    bool storeParallel(mlir::Operation *term, mlir::ValueRange vals, mlir::ValueRange dests);
    // Lowers a region whose single block ends in `terminator_name`; stores the terminator's
    // operands into `dests`. A region ending in a leaving terminator (lowerLeavingTerminator) is
    // lowered as that.
    bool lowerYieldRegion(mlir::Region &region, llvm::StringRef terminator_name, mlir::ValueRange dests);
    // Pushes the dispatch key of an int, chr or constructor eco.case (EcoToLLVMControlFlow.cpp
    // CaseOpLowering): a long for case_kind int, else an int; sets `is_long`. False on an error.
    bool pushCaseKey(mlir::Operation *op, llvm::StringRef kind, SsaKind sk, bool &is_long);
    // Materialises a 0/1 int from a conditional branch: emits `branch(true_label)` via the
    // callback after the operands are pushed, then stores into `dest`.
    void condToBool(mlir::Value dest, llvm::function_ref<void(Label)> branch);

    // ----- Op groups -----
    // JvmOpsScalar.cpp
    bool lowerScalarOp(mlir::Operation *op, bool &handled);
    bool lowerArithOp(mlir::Operation *op, bool &handled);
    // JvmOpsHeap.cpp
    bool lowerHeapOp(mlir::Operation *op, bool &handled);
    // JvmOpsCall.cpp
    bool lowerCallOp(mlir::Operation *op, bool &handled);
    bool lowerCall(mlir::Operation *op);
    bool lowerPapCreate(mlir::Operation *op);
    bool lowerPapCreateGroup(mlir::Operation *op);
    bool lowerPapExtend(mlir::Operation *op);
    // JvmOpsList.cpp
    bool lowerListOp(mlir::Operation *op, bool &handled);
    bool lowerFilterMap(mlir::Operation *op);

    const SymbolMap &syms;                    // The module's symbols.
    ClassWriter &cw;                          // The class receiving the method.
    const FuncSym &fn;                        // The function being lowered.
    CodeBuilder cb;                           // Its method body.
    llvm::DenseMap<mlir::Value, Local> locals; // SSA value -> local.
    llvm::DenseSet<mlir::Value> forwarded;    // Values passed on the operand stack, not a local.
    llvm::DenseSet<mlir::Operation *> sunk;   // Projections emitted at their single use.
    llvm::DenseMap<mlir::Value, unsigned> wide_params; // Wide function: argument -> index in args[].
    struct JoinpointLabels {
        Label body;            // The body block (jump target).
        Label exit;            // After the joinpoint.
        mlir::Block *block;    // The body block, whose arguments receive a jump's operands.
    };
    llvm::DenseMap<int64_t, JoinpointLabels> joinpoints; // eco.joinpoint id -> labels (CGEN_031: unique).
    std::string error;                        // First error; empty while none.
    u32 code_length = 0;                      // Bytecode bytes after a successful run.
};

// Emits the generic closure entry of `f` (D5): `static Object <entry>(Object[] slots)` unboxing
// slot i to parameter i of `f`, calling it and boxing the result. Returns "" or an error.
std::string emitClosureEntry(ClassWriter &cw, const FuncSym &f);

// Splits UTF-8 text into pieces of at most `max` bytes of modified UTF-8, at code-point
// boundaries (for CONSTANT_Utf8 entries; JvmOpsHeap.cpp).
std::vector<std::string> splitUtf8(llvm::StringRef s, size_t max);

// The text of an eco.string_literal value as UTF-8: the value itself when it is valid UTF-8, else the
// string the native lowering stores for it (utf8ToUtf16's lenient decoding, U+FFFD for a stray
// byte), or nullopt when that has an unpaired surrogate (JvmOpsHeap.cpp).
std::optional<std::string> stringLiteralText(llvm::StringRef raw);

// The profile switch that removes `op_name` from compiler output, or "" if none is known.
std::string profileHintFor(llvm::StringRef op_name);

} // namespace eco::jvm

#endif // ECO_JVM_JVMFUNCTION_H
