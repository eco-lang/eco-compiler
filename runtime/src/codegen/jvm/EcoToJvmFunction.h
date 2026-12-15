//===- EcoToJvmFunction.h - converting one eco function to a jvm method -----===//
//
// Internal to the eco -> jvm conversion (JvmConversion.h; plans/jvm-phase3-05-
// conversion.md). A FunctionConverter turns one func.func into one static
// jvm.method in SSA form, through the per-op conversions, which are written
// as the instruction sequences they stand for against MethodBuilder
// (JvmSsaBuilder.h):
//
//   * every eco value (op result, block argument) is one variable of the
//     builder; it is defined once, where its op stands, and read where it is
//     used, so it becomes one jvm SSA value (a value defined in both arms of a
//     case or carried by a loop becomes a block argument at the join);
//   * constants (arith.constant, eco.constant, eco.constant.null_cons,
//     eco.string_literal) are marked jvm.remat, so jvm-stackify re-emits them at
//     each use; a projection used once in its eco block is marked jvm.sink, so
//     jvm-stackify evaluates it at that use; the arguments of a wide function
//     (over 255 parameter slots, passed as one Object[]) are read from the array
//     at entry and marked jvm.remat (read again at each use, with no local);
//   * region ops (eco.case, scf.while, scf.for, scf.if, eco.joinpoint) become
//     labels and branches; their terminators (eco.yield, scf.condition,
//     scf.yield) assign the values they define and branch. eco.jump assigns
//     the joinpoint body's arguments (a parallel move) and branches to the body;
//     eco.return directly in a joinpoint region branches past the joinpoint, as
//     the native lowering does (EcoToLLVMControlFlow.cpp).
//
// The op groups live in EcoToJvmScalar.cpp (constants, arithmetic,
// comparisons), EcoToJvmHeap.cpp (objects, boxing, strings, lists, debug),
// EcoToJvmCall.cpp (calls and closures), EcoToJvmList.cpp (list templates), EcoToJvmListCursor.cpp
// ((node, idx) cursors for scf.while list walks), EcoToJvmSpan.cpp (span
// ops and their cursor classes), EcoToJvmHash.cpp
// (the value-hash ops) and EcoToJvmArray.cpp (array templates);
// control flow in EcoToJvmFunction.cpp.
//
// Any op, type or attribute the conversion does not support is an error naming
// the op and the function; nothing is skipped.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JVM_ECOTOJVMFUNCTION_H
#define ECO_JVM_ECOTOJVMFUNCTION_H

#include "CodeBuilder.h"
#include "EcoToJvmClosures.h"
#include "EcoToJvmEquality.h"
#include "JvmSsaBuilder.h"
#include "JvmSymbols.h"
#include "JvmTypes.h"

#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/Operation.h"
#include "mlir/IR/Value.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLFunctionalExtras.h"

#include <map>
#include <optional>
#include <functional>
#include <string>
#include <vector>

namespace eco::jvm {

/**
 * The String literals of one generated class (JVM phase 5 H6): one static field `$s<k>` per distinct non-empty decoded text, in
 * first-use order, set once in the class initialiser through eco.runtime.EStrs.lit.
 */
struct ClassLiterals {
    std::string cls;                               // The class's internal name.
    std::vector<std::string> texts;                // Field k's text (UTF-8, as stringLiteralText decodes it).
    std::map<std::string, size_t> index;           // text -> k.
    // The field of `text` (added on first use).
    std::string fieldOf(const std::string &text) {
        auto [it, added] = index.emplace(text, texts.size());
        if (added) {
            texts.push_back(text);
        }
        return "$s" + std::to_string(it->second);
    }
};

// Adds the literal fields of `lits` to `cw` and their initialiser: `<clinit>` itself when the code
// fits in `split_bytes` (final fields), else helpers `$lits<j>` of at most `split_bytes` each that
// `<clinit>` calls in order (the fields then not final). Returns "" or an error.
std::string emitClassLiterals(ClassBuilder &cw, const ClassLiterals &lits, size_t split_bytes);

/**
 * Converts one defined function into a static method of a class.
 */
class FunctionConverter {
public:
    // A lowerer for `fn` (an entry of `syms`) into `cw`; `plan` holds the module's closure classes.
    // Non-empty String literals are reads of the class's literal fields in `lits` (EStr literals, H6).
    // `eqs` (optional) holds the module's typed equality methods (EcoToJvmEquality.h).
    FunctionConverter(const SymbolMap &syms, const closures::ClosurePlan &plan, ClassBuilder &cw, const FuncSym &fn,
                      ClassLiterals &lits, const equality::EqPlan *eqs = nullptr, u16 access = Acc::Public | Acc::Static);

    // Converts the body and adds the method to the class. Returns "" on success, else the first
    // error, naming the function.
    std::string run();

    // ----- Template outlining (JVM_CGEN_014, EcoToJvmList.cpp) -----
    // The helpers made in one class: a key identifying a template instance's expansion -> its method.
    struct OutlineState {
        std::map<std::string, std::string> helpers; // Shared instances (direct templates).
        size_t next = 0;                            // The next helper number in the class.
    };
    // Which list templates run() outlines into helpers of `state`: 0 none (the default), 1 the mapN and
    // filter_map instances, 2 every outlinable instance.
    void setOutline(int level, OutlineState *state) {
        outline_level = level;
        outline_state = state;
    }
    // The list templates run() expanded inline with chunk arms, and those it outlined.
    size_t inlineTemplates() const { return inline_templates; }
    size_t outlinedTemplates() const { return outlined_templates; }
    // Converts template `op` (of another function) as the body of this method, a helper whose
    // parameters are `live_ins`; adds the method to the class. "" on success, else the error.
    std::string runTemplateHelper(mlir::Operation *op, llvm::ArrayRef<mlir::Value> live_ins);


private:
    // ----- Values -----
    // The kind of v's type; records an error (and returns Ref) for an unsupported type.
    SsaKind kindOf(mlir::Value v, mlir::Operation *where);
    // The variable of v, created on first use.
    Local local(mlir::Value v);
    // Makes v use local `l` (aliasing; the kinds must agree).
    void bindLocal(mlir::Value v, Local l);
    // Pushes v.
    void push(mlir::Value v);
    // Pops the top of the stack into v's variable.
    void pop(mlir::Value v);
    // True when `op` is a constant (defined once, marked jvm.remat).
    static bool isRemat(mlir::Operation *op);
    // Pushes the value of the constant `op`.
    void emitConstant(mlir::Operation *op);
    // True for the projections (eco.project.*), which are pure and may be evaluated at their use.
    static bool isProjection(mlir::Operation *op);
    // Pushes the value of projection `op` (EcoToJvmHeap.cpp).
    bool emitProjection(mlir::Operation *op);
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

    // ----- Structure (EcoToJvmFunction.cpp) -----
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
    // EcoToJvmHash.cpp
    bool lowerHashOp(mlir::Operation *op, bool &handled);
    // EcoToJvmScalar.cpp
    bool lowerScalarOp(mlir::Operation *op, bool &handled);
    bool lowerArithOp(mlir::Operation *op, bool &handled);
    // EcoToJvmHeap.cpp
    bool lowerHeapOp(mlir::Operation *op, bool &handled);
    // EcoToJvmCall.cpp
    bool lowerCallOp(mlir::Operation *op, bool &handled);
    bool lowerCall(mlir::Operation *op);
    bool lowerPapCreate(mlir::Operation *op);
    bool lowerPapCreateGroup(mlir::Operation *op);
    bool lowerPapExtend(mlir::Operation *op);
    bool lowerProjectClosure(mlir::Operation *op);
    // The form of a closure application (cached).
    const closures::SitePlan &sitePlan(mlir::Operation *op);
    // False when `use` never reads the closure value at run time (a direct template callback, a
    // traced direct call or typed PAP, a traced eco.project.closure, an elided partial application).
    bool readsClosure(mlir::OpOperand &use);
    // True when `op` (an eco.papCreate or a typed partial eco.papExtend) is not emitted: no use
    // reads its result.
    bool isElided(mlir::Operation *op);
    // True when `v` traces to a creation with self-capture slots (its result is then read).
    bool traceHasSelf(mlir::Value v);
    // Pushes `v` converted to kind `to`.
    void pushAs(mlir::Value v, SsaKind to, mlir::Operation *where);
    // Converts the boxed result of a closure entry to kind k (Closure.resultJ/D/C; Bool: Rt.unboxBool).
    void fromObject(SsaKind k);
    // The entry choice (closures-and-calls.md §8) for applying `closure` to `args` with the site signature `sig`;
    // pops the result into `result`.
    void emitEntryCall(mlir::Value closure, mlir::ValueRange args, mlir::Value result, const std::string &sig,
                       mlir::Operation *op);
    // The same with the closure pushed by `pushClosure` (DirectOver: a local holding the target's result).
    void emitEntryCallOn(const std::function<void()> &pushClosure, mlir::ValueRange args, mlir::Value result,
                         const std::string &sig, mlir::Operation *op);
    // EcoToJvmList.cpp
    bool lowerListOp(mlir::Operation *op, bool &handled);
    bool lowerFilterMap(mlir::Operation *op);
    // A template op whose `callee` can be called directly (a defined or kernel function, not wide,
    // one result, taking the op's captures and then `nargs` arguments), or nullptr.
    const FuncSym *directCallee(mlir::Operation *op, size_t kernel_operands, size_t nargs);
    // Expands a template op with a direct callee inline (typed heads, typed result cells, no closure).
    // `done` is false when the op is not one this expands (it then takes the ListOps path).
    bool lowerListDirect(mlir::Operation *op, bool &done);
    // elm/core's List.range (plan 04 S5, JVM_CGEN_013): when this function is List_range_$_<n> with
    // elm/core's exact body (Empty, a call of List_rangeHelp_$_<m>(lo, hi, Empty), its return), emits the
    // whole method as `return ChunkBuilder.range(lo, hi, Empty)` and returns true; false (nothing
    // emitted) for any other function.
    bool lowerListRangeBody();
    // EcoToJvmArray.cpp: the eco.array.* templates (a loop at the call site with a direct callee,
    // else the JsArray kernel or its typed twin).
    bool lowerArrayOp(mlir::Operation *op, bool &handled);
    bool lowerArrayDirect(mlir::Operation *op, const FuncSym &f, size_t kernel_operands);
    // EcoToJvmString.cpp: the eco.string.* callback templates and eco.parser.is_sub_char (a loop over
    // the Chars at the call site with a direct callee, else the String / Parser kernel or twin).
    bool lowerStringTemplateOp(mlir::Operation *op, bool &handled);
    bool lowerStringDirect(mlir::Operation *op, const FuncSym &f, size_t kernel_operands);
    // True when `use` is the callback operand of a template op that lowerListDirect (or
    // lowerFilterMap, or lowerArrayDirect) expands with a direct call, so the closure is not read there.
    bool directCallbackUse(mlir::OpOperand &use);
    // Converts the value on top of the stack from kind `from` to kind `to` (box, unbox or nothing).
    void convertTop(SsaKind from, SsaKind to, mlir::Operation *where);
    // Pushes the head of the cell in `cur` (a Cons) as slot letter `l` (O: boxed, through Cons.head()).
    void pushHead(Local cur, char l);
    // cur = cur.tail() (a chunk view's computed tail, plan 04).
    void advanceCell(Local cur);
    // One list read element by element by an inline template (plan 04 S3): the list position `cur`, and
    // while the run of a chunk view of the template's element letter is being read, that run's backing
    // `arr` and the indices `i` (next) and `end` (both 0 outside a run).
    struct ListReader {
        Local cur;
        Local arr;
        Local i;
        Local end;
        Local x;   // The element just fetched, at the letter's JVM type.
        char letter;
    };
    // A reader of `list`'s elements as letter `l`.
    ListReader newListReader(mlir::Value list, char l);
    // Fetches the reader's next element into `x`, first to last, reading a Chunk<l>'s run from its
    // backing without views; branches to `end` when the list is exhausted.
    void fetchElement(ListReader &r, Label end);
    // True when the inline templates read chunk runs (ECO_JVM_LIST_CHUNK_ARMS, default on).
    static bool chunkArmsEnabled();
    // Calls `f` with the op's captures and then `args` (each pushes one value of the given kind),
    // converting each to f's parameter kind. Leaves f's result on the stack; returns its kind.
    SsaKind callDirect(const FuncSym &f, mlir::ValueRange captures,
                       const std::vector<std::pair<std::function<void()>, SsaKind>> &args, mlir::Operation *op);

    // Pushes the String literal `text` (decoded): Empty for "", else the class's literal field.
    void pushStringLiteral(const std::string &text);

    // ----- Spans (EcoToJvmSpan.cpp; JVM phase 6 K1, K10, JVM_SPAN_001) -----
    // One cursor class: the op that makes its span (eco.span.alloc or eco.span.cursor) and the hidden
    // locals the lowering keeps for it: the span's typed array and, for a cursor over a published
    // object (eco.span.cursor), the offset of its first element in that array. A cursor is an int
    // position relative to that offset.
    struct SpanRoot {
        mlir::Operation *op = nullptr;  // eco.span.alloc or eco.span.cursor.
        bool built = false;             // An eco.span.alloc: the span is being written.
        bool has_base = false;          // An eco.span.cursor: `base` holds the offset.
        bool bound = false;             // The locals exist (the root has been lowered).
        Local array;                    // The span's array ([B for the bytes family).
        Local base;                     // The offset (int), when has_base.
    };
    // The cursor-class pre-pass: a union-find over the function's cursor-typed values through op
    // results and the block arguments, results and yields of scf.while / scf.if / scf.for / eco.case
    // / eco.joinpoint, each class resolved to its one root. A cursor with no root, a class with two,
    // or a root of a family the JVM does not lower is an error (JVM_CGEN_003). False on an error.
    bool analyseCursors();
    // The span ops of the bytes family (encoder side), eco.string.utf8_width / utf8_encode and
    // eco.bytes.encoder_width / encoder_write.
    bool lowerSpanOp(mlir::Operation *op, bool &handled);
    // The root of `cursor`'s class (bound by lowering its root first), or null after an error.
    SpanRoot *spanRootOf(mlir::Value cursor, mlir::Operation *where);
    // Pushes the absolute array index of `cursor` (its value, plus the root's base when it has one).
    void pushSpanIndex(mlir::Value cursor, const SpanRoot &root);

    std::vector<SpanRoot> span_roots;                     // The function's cursor classes.
    llvm::DenseMap<mlir::Value, unsigned> cursor_class;    // cursor value -> index in span_roots.

    // ----- List tag peepholes (EcoToJvmHeap.cpp; JVM phase 6 K2, JVM_CGEN_011) -----
    // Finds every eco.get_tag whose uses are all `arith.cmpi eq|ne` against the i32 constant 0xFFFD (the
    // tag only Empty reports), or 1 when its operand is proven a list; such a get_tag is not emitted
    // and its compares become `== Empty.INSTANCE` / `instanceof Cons` (lowerTagTest).
    void analyseTagTests();
    // An arith.cmpi of an elided get_tag; `handled` false for any other op.
    bool lowerTagTest(mlir::Operation *op, bool &handled);
    llvm::DenseSet<mlir::Operation *> elided_tags;        // The get_tags that are not emitted.

    // ----- List cursors (EcoToJvmListCursor.cpp; JVM phase 6 plan 04 S3) -----
    // Finds the scf.while list walks (EcoListCursor's analysis on eco ops): a loop-carried !eco.value
    // used only by get_tag, eco.case dispatch, list_head and the list_tail steps of its step tree,
    // forwarded by the condition at its own position, and the escape slots such walks end in. Each
    // carried value gets an int index (list_idx): the position (node, idx), idx non-zero only inside a
    // chunk's run.
    void analyseListCursors();
    // A list_head of a walked position or a list_tail step of one; `handled` false for any other op.
    bool lowerListCursorOp(mlir::Operation *op, bool &handled);
    // After a yield stored `vals` into `dests`: each destination with an index gets its value's index
    // (0 for a value that is not a carried position).
    void storeCursorIndices(mlir::ValueRange vals, mlir::ValueRange dests);
    // After scf.while `op` exits: each used result at a carried position becomes a list value (a view
    // when its index is not 0).
    void materialiseCursorResults(mlir::Operation *op);
    llvm::DenseMap<mlir::Value, Local> list_idx;          // A carried position's index.
    llvm::DenseMap<mlir::Value, char> walk_letter;        // A walk's after argument -> its chunk letter, or 0.
    llvm::DenseSet<mlir::Operation *> cursor_heads;       // list_head ops reading a walked position.
    llvm::DenseSet<mlir::Operation *> cursor_steps;       // list_tail ops stepping a walk.

    ClassLiterals &lits;                      // The class's literal fields.
    const SymbolMap &syms;                    // The module's symbols.
    const closures::ClosurePlan &plan;        // The module's closure classes.
    const equality::EqPlan *eqs;              // The module's typed equality methods, or null.
    llvm::DenseMap<mlir::Operation *, closures::SitePlan> site_plans; // Closure applications' forms.
    llvm::DenseMap<mlir::Operation *, bool> elided_memo;             // isElided, memoised.
    ClassBuilder &cw;                            // The class receiving the method.
    const FuncSym &fn;                        // The function being lowered.
    std::unique_ptr<MethodBuilder> cb_owner;     // Its method body (owns `cb`).
    MethodBuilder &cb;                           // Its method body.
    llvm::DenseMap<mlir::Value, Local> locals; // eco value -> its variable.
    llvm::DenseSet<mlir::Operation *> sinkable; // The projections marked jvm.sink.
    struct JoinpointLabels {
        Label body;            // The body block (jump target).
        Label exit;            // After the joinpoint.
        mlir::Block *block;    // The body block, whose arguments receive a jump's operands.
    };
    llvm::DenseMap<int64_t, JoinpointLabels> joinpoints; // eco.joinpoint id -> labels (CGEN_031: unique).
    std::string error;                        // First error; empty while none.
    int outline_level = 0;                    // Template outlining (setOutline).
    OutlineState *outline_state = nullptr;
    size_t inline_templates = 0;
    size_t outlined_templates = 0;
    // Emits a call of the helper of template `op` when the outline level selects it and it can be
    // outlined (done true), else nothing (done false).
    bool outlineTemplate(mlir::Operation *op, bool &done);
};

// Splits UTF-8 text into pieces of at most `max` bytes of modified UTF-8, at code-point
// boundaries (for CONSTANT_Utf8 entries; EcoToJvmHeap.cpp).
std::vector<std::string> splitUtf8(llvm::StringRef s, size_t max);

// The text of an eco.string_literal value as UTF-8: the value itself when it is valid UTF-8, else the
// string the native lowering stores for it (utf8ToUtf16's lenient decoding, U+FFFD for a stray
// byte), or nullopt when that has an unpaired surrogate (EcoToJvmHeap.cpp).
std::optional<std::string> stringLiteralText(llvm::StringRef raw);

// Kernel operands (after the callback, before the captures) and callee arguments of an eco.array.*
// template op, or {0, 0} for any other op (EcoToJvmArray.cpp).
std::pair<size_t, size_t> arrayDirectShape(llvm::StringRef op_name);
// The same for the String callback templates and eco.parser.is_sub_char (EcoToJvmString.cpp).
std::pair<size_t, size_t> stringDirectShape(llvm::StringRef op_name);

// H9 uncons fusion (EcoToJvmUncons.cpp), run on the eco module before the conversion: rewrites every
// eligible String.uncons site (and a dropLeft feeding it); returns the number of sites. Off when
// ECO_UNCONS_FUSION is "0".
bool unconsFusionEnabled();
unsigned fuseUncons(mlir::ModuleOp module);
// Tuple scrutinee forwarding (EcoToJvmUncons.cpp, JVM_CGEN_015), run on the eco module before the
// conversion: a tuple2/tuple3 construct used only by projections of it is replaced by its operands.
// Returns the number of tuples removed. Off when ECO_JVM_TUPLE_FORWARD is "0".
unsigned forwardTupleProjections(mlir::ModuleOp module);

// The profile switch that removes `op_name` from compiler output, or "" if none is known.
std::string profileHintFor(llvm::StringRef op_name);

} // namespace eco::jvm

#endif // ECO_JVM_ECOTOJVMFUNCTION_H
