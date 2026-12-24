//===- EcoToJvmFunction.h - converting one eco function to a jvm method -----===//
//
// An Elm function reaches the JVM back end as an MLIR function: one block of ops
// whose control flow is nested, a case or a loop being an op that holds its
// branches as regions. A JVM method is a flat list of instructions with jumps.
// This component turns the first into the second, one function at a time.
//
// `FunctionConverter` does that. It writes each op as the JVM instructions the op
// stands for, by calls to a `MethodBuilder` (JvmSsaBuilder.h). "Push" and "pop"
// below refer to that builder's stack. The builder does not write bytecode: it
// makes a `jvm.method` op in SSA form, which later passes turn into bytecode. A
// few ideas explain most of the code:
//
//   * A value of the eco program, an op's result or a block argument, normally has
//     one variable of the builder. The op that defines the value pops it into the
//     variable, and each op that uses the value pushes it from there. How the
//     variable holds it is given by the value's kind (`SsaKind`, JvmTypes.h).
//   * An op with regions becomes labels and branches. The op that ends a region
//     stores the values it passes on into the variables of whatever receives them,
//     and then control goes on there. The builder's stack is empty at every label
//     and branch, so values pass between blocks only in variables.
//   * Some values are cheaper to compute again, or later, than to keep. Two marks
//     on the emitted ops say so to the pass that assigns locals (JvmStackify.h).
//     Constants are marked `jvm.remat`: they are emitted again at each use. A
//     projection, which reads a field of an object, may be marked `jvm.sink` if it
//     has one use, in its own block: the pass can then evaluate it there.
//   * An op, type or attribute that the conversion finds it cannot lower is an
//     error that names the function, and nothing is skipped in silence. The first
//     error is kept, and the function then gets no method.
//
// A wide function is one whose parameters take more than 255 slots, the JVM's
// limit. Its method takes one `Object[]`. The arguments are read from the array
// at entry, by ops marked `jvm.remat`, so that they need no locals.
//
// Decisions that need the whole module are made before: which method each function
// becomes (`SymbolMap`), which closure classes exist and how each application
// reaches its target (`closures::ClosurePlan`), and which types have an equality
// method (`equality::EqPlan`).
//
// The member functions are defined in several files, by the ops they lower:
//
//   EcoToJvmFunction.cpp     values, errors, the order of dispatch, control flow
//   EcoToJvmScalar.cpp       arithmetic and comparisons
//   EcoToJvmHeap.cpp         constants, objects, boxing, projections, strings, debug
//   EcoToJvmCall.cpp         calls and closures
//   EcoToJvmList.cpp         list templates
//   EcoToJvmListCursor.cpp   loops that walk a list
//   EcoToJvmSpan.cpp         spans, which are runs of bytes being written or read
//   EcoToJvmHash.cpp         value hashes
//   EcoToJvmArray.cpp        array templates
//   EcoToJvmString.cpp       string templates
//
// A template is an op that walks or builds a list, an array or a String by calls
// of a callback, such as `eco.list.map`. If the callback's function is known, the
// loop is usually expanded where the op stands and calls the function directly.
//
// The header also declares two rewrites of the eco module that are meant to run
// before the conversion, `fuseUncons` and `forwardTupleProjections`. They are
// defined in EcoToJvmUncons.cpp.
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

/// The non-empty String literals that the methods of one generated class use.
///
/// Each distinct text has a static field of the class, `$s<k>`, where `k` counts the texts in the order of first use.
/// Methods read the fields. `emitClassLiterals` adds them to the class, with the code that sets them when the class is
/// initialised. `texts` and `index` hold the same texts, a rule that only `fieldOf` keeps.
struct ClassLiterals {
    std::string cls;                               ///< The class's internal name.
    std::vector<std::string> texts;                ///< The text of field `k`, as `stringLiteralText` returns it.
    std::map<std::string, size_t> index;           ///< From a text to its `k`.
    /// Returns the name of the field that holds `text`, and adds the text if it is new.
    std::string fieldOf(const std::string &text) {
        auto [it, added] = index.emplace(text, texts.size());
        if (added) {
            texts.push_back(text);
        }
        return "$s" + std::to_string(it->second);
    }
};

/// Adds the fields of `lits` to `cw`, the builder of the class they belong to, with the class initialiser that sets
/// them. Adds nothing if there are no literals.
///
/// If the code that sets them is estimated to fit in `split_bytes` bytes, it is all in `<clinit>` and the fields are
/// final. Otherwise it is divided among methods `$lits<j>`, which `<clinit>` calls in order, and the fields are not
/// final, since only the initialiser itself may set a final field. Each such method is estimated to fit too, unless it
/// holds a single literal.
///
/// Returns an empty string, or a message if adding a member fails. Members added before the failure stay.
std::string emitClassLiterals(ClassBuilder &cw, const ClassLiterals &lits, size_t split_bytes);

/// The conversion of one MLIR function into one static method of a class.
///
/// Construct one for each method and call `run` once, or `runTemplateHelper` once for a helper method. It keeps
/// references to everything its constructor is given but `access`, so all of that must outlive it. The function's ops
/// must not change while it is in use. A converter that has been moved from may only be destroyed.
///
/// The op-lowering functions share a convention. A `bool` result is false if the function stopped at an error, which
/// has then been recorded. True does not prove that there was none, because some errors are recorded without stopping:
/// `run` looks at the record at the end. A function with a `handled` or `done` parameter sets it to whether it has
/// dealt with the op. If it sets it to false and returns true, it has emitted nothing and the next one may be tried.
class FunctionConverter {
public:
    /// Starts the method for `fn` in the class `cw`, with the flags `access`.
    ///
    /// `fn` is the entry in `syms` of a function with a body, or a record made for a helper method. `plan` holds the
    /// closure classes of the module. String literals are read from fields that are added to `lits`, which must be
    /// for the same class. `eqs` holds the typed equality methods; if it is null, every `eco.value.eq` uses the
    /// general comparison.
    FunctionConverter(const SymbolMap &syms, const closures::ClosurePlan &plan, ClassBuilder &cw, const FuncSym &fn,
                      ClassLiterals &lits, const equality::EqPlan *eqs = nullptr, u16 access = Acc::Public | Acc::Static);

    /// Converts the function's body and adds the method to the class. Returns an empty string, or a message with the
    /// first error, which names the function.
    ///
    /// The body must have at least one block, and more than one is an error. After an error the method is not in the
    /// class, but literals and helper methods made on the way may be.
    std::string run();

    // Template outlining: moving the loop of a list template out of the method, into a helper method that the method
    // calls. It makes a large method smaller.

    /// The helper methods for list templates that one class has so far. Converters of the same class share it, so that
    /// no two helpers have the same number and equal instances of a template share a helper, except those of
    /// `eco.list.filter_map`, which get one each.
    ///
    /// It describes methods that are in the class. A caller that removes some of them again must go back to the state
    /// from before they were added.
    struct OutlineState {
        std::map<std::string, std::string> helpers; ///< From what identifies an instance's expansion to its method.
        size_t next = 0;                            ///< The number that the next helper of the class gets.
    };
    /// Chooses which list templates `run` moves into helpers. Call it before `run`.
    ///
    /// Level 0, the initial setting, moves none. Level 1 moves the instances of `eco.list.map2` to `eco.list.map5`
    /// and `eco.list.filter_map`, and level 2 every instance that can be moved. The others stay where they are, for
    /// example an `eco.list.map` whose callback is not called directly, or an `eco.list.filter_map` whose regions use
    /// values from outside the op. Nothing is moved if `state` is null, or if `ECO_JVM_LIST_CHUNK_ARMS` was `0` in
    /// the environment when a converter first looked at it. `state` belongs to the caller and must outlive the
    /// converter.
    void setOutline(int level, OutlineState *state) {
        outline_level = level;
        outline_state = state;
    }
    /// Returns how many list templates have been expanded in this method itself, or 0 if `ECO_JVM_LIST_CHUNK_ARMS`
    /// was `0` in the environment when a converter first looked at it. A template that calls the runtime's list
    /// functions instead is not counted.
    size_t inlineTemplates() const { return inline_templates; }
    /// Returns how many list templates of this method have become calls of helpers.
    size_t outlinedTemplates() const { return outlined_templates; }
    /// Makes the method a helper that computes the result of the list template `op`, and adds it to the class. Returns
    /// an empty string, or a message with the first error.
    ///
    /// `op` belongs to the function being converted by another converter. `live_ins` are the values from outside the op
    /// that its expansion reads. They become the parameters of the method, in this order, so the `FuncSym` given to the
    /// constructor must have a descriptor that matches them and the result of `op`.
    std::string runTemplateHelper(mlir::Operation *op, llvm::ArrayRef<mlir::Value> live_ins);


private:
    // ----- Values -----
    /// Returns the kind of `v`. If its type is not supported, records an error about `where`, which may be null, and
    /// returns `Ref`.
    SsaKind kindOf(mlir::Value v, mlir::Operation *where);
    /// Returns the variable of `v`, which is created at the first request.
    Local local(mlir::Value v);
    /// Makes `l` the variable of `v`, so that `v` shares it with whatever else uses `l`. The variable must be of the
    /// type that the kind of `v` calls for, which is not checked.
    void bindLocal(mlir::Value v, Local l);
    /// Pushes `v`.
    void push(mlir::Value v);
    /// Pops the top of the stack into the variable of `v`.
    void pop(mlir::Value v);
    /// Returns whether `op` is a constant that `emitConstant` can push, which `lowerOp` marks `jvm.remat`. A string
    /// literal for which `stringLiteralText` has no text is not one, and is an unsupported op.
    static bool isRemat(mlir::Operation *op);
    /// Pushes the value of `op`, which must be a constant that `isRemat` accepts.
    void emitConstant(mlir::Operation *op);
    /// Returns whether `op` reads a field of a constructor, record or tuple, or the head or tail of a list. Such an op
    /// has no side effects, so it may be evaluated at its use.
    static bool isProjection(mlir::Operation *op);
    /// Pushes the field that `op` reads, which must be a projection, converted to the kind of its result. The
    /// instructions are marked `jvm.sink` if `op` is in `sinkable`.
    bool emitProjection(mlir::Operation *op);
    /// Pushes `v` as an object, boxed if it is not one already.
    void pushBoxed(mlir::Value v);
    /// Replaces the value of kind `k` on top of the stack by its box. An `I32` is taken to be a Char.
    void box(SsaKind k);
    /// Replaces the box on top of the stack by its value of kind `k`. The object must be a box of that kind.
    void unbox(SsaKind k);
    /// Pushes a new `Object[]` that holds `vals`, boxed as `pushBoxed` does.
    void pushObjectArray(mlir::ValueRange vals);
    /// Emits a call of the static method `name` of `eco.runtime.Rt`, with the descriptor `desc`.
    void callRt(const char *name, const char *desc);

    // ----- Errors -----
    /// Records the error `msg`, unless there is one already, and returns false. The message gets the name of `op`,
    /// which may be null, and the name of the function.
    bool fail(mlir::Operation *op, const std::string &msg);
    /// Records that `op` is not supported, unless there is an error already, and returns false. The message has the
    /// hint of `profileHintFor`, if there is one.
    bool unsupported(mlir::Operation *op);

    // ----- Structure -----
    /// Lowers the ops of `block` up to its terminator, which it does not lower but puts into `term`. A block without a
    /// terminator is an error, and so is an error that the builder has recorded by the end of an op. If the result is
    /// false, `term` is null. The op that `term` points to belongs to the block.
    bool lowerBlock(mlir::Block &block, mlir::Operation *&term);
    /// Lowers one op that is not a terminator.
    ///
    /// Constants that `isRemat` accepts, `eco.case`, `eco.joinpoint`, `scf.while`, `scf.for`, `scf.if` and the accesses
    /// to globals (`eco.load_global` and `eco.store_global`) are dealt with here. Any other op is offered to the op
    /// groups below in a fixed order, and is unsupported if none takes it.
    bool lowerOp(mlir::Operation *op);
    /// Emits the return from the function for an `eco.return` or `func.return`, whose operands must have the types
    /// the function declares. In a CAF, a function without parameters whose value is kept once it has been computed,
    /// it also stores the value in the CAF's field. An `eco.crash` is lowered as `lowerLeavingTerminator` does, and
    /// any other op is an error.
    bool lowerReturn(mlir::Operation *op);
    /// Lowers an `eco.case`: selects one region by the scrutinee, runs it and stores what it yields as the results.
    ///
    /// The region for a key that matches no tag is the one the native compiler takes: the last region, except in a
    /// two-way case for which `eco::caseLowersToScfIf` is true, where it is the first.
    bool lowerCase(mlir::Operation *op);
    /// Lowers an `scf.while`. The before region runs first and ends with a condition. While that is true, the after
    /// region runs and then the before region again.
    bool lowerWhile(mlir::Operation *op);
    /// Lowers an `scf.for` over an `i64` or `i32`. The body runs while the induction variable is below the upper bound,
    /// as signed numbers, or as unsigned ones if the op has `unsignedCmp`. The step must be positive, which is not
    /// checked.
    bool lowerFor(mlir::Operation *op);
    /// Lowers an `scf.if`. The else region may be absent if the op has no results.
    bool lowerIf(mlir::Operation *op);
    /// Lowers an `eco.joinpoint`, a piece of code (the body) that `eco.jump` ops can jump to with arguments. Its second
    /// region, the continuation, is what runs first. If the continuation is absent, control passes the joinpoint and
    /// the body is not run.
    ///
    /// The body can jump to its own joinpoint, which makes a loop. An `eco.return` directly in either region goes to
    /// the code after the joinpoint. It is an error if a joinpoint that encloses this one has the same id.
    bool lowerJoinpoint(mlir::Operation *op);
    /// Lowers an `eco.jump`: passes its operands to the arguments of the joinpoint's body and branches there. The op
    /// must be inside the joinpoint it names, in either region.
    bool lowerJump(mlir::Operation *op);
    /// Lowers a leaving terminator, which means an `eco.crash`, `eco.jump`, `eco.return` or `func.return`. Sets
    /// `handled` to false for any other.
    ///
    /// A return directly in the function leaves the function. A return directly in a region of a joinpoint goes to the
    /// code after the joinpoint, and its operands are dropped, as the native compiler does. Anywhere else a return is
    /// an error.
    bool lowerLeavingTerminator(mlir::Operation *term, bool &handled);
    /// Stores `vals` into the variables of `dests`, one after the other, with their list indices (`list_idx`). It is an
    /// error if the numbers or the kinds differ. `term` is the op that errors name.
    ///
    /// No value may share a variable with a destination that is stored before it. Use `storeParallel` where one could.
    bool storeYield(mlir::Operation *term, mlir::ValueRange vals, mlir::ValueRange dests);
    /// Stores `vals` into the variables of `dests` as one step: all values are read before any variable is written, so
    /// a value may be one of the destinations. Checks as `storeYield` does. List indices are not stored.
    bool storeParallel(mlir::Operation *term, mlir::ValueRange vals, mlir::ValueRange dests);
    /// Lowers `region`, which must have one block without arguments, and stores the operands of its terminator into
    /// the variables of `dests`. Control then runs on into what is emitted next.
    ///
    /// The terminator must be a `terminator_name` op or a leaving terminator. After a leaving one nothing is stored in
    /// `dests`, and control does not run on. The verifier of `eco.case` accepts only an `eco.yield` at the end of a
    /// region.
    bool lowerYieldRegion(mlir::Region &region, llvm::StringRef terminator_name, mlir::ValueRange dests);
    /// Pushes the key of `op`, an `eco.case` that is not a string case: what is compared with the tags.
    ///
    /// `kind` is the op's `case_kind` and `sk` the kind of its scrutinee. The key is the number itself for an `i1`, an
    /// Int or a Char, and otherwise the constructor tag. Sets `is_long` to whether it is a long, as for an Int, or an
    /// int.
    bool pushCaseKey(mlir::Operation *op, llvm::StringRef kind, SsaKind sk, bool &is_long);
    /// Stores 1 in the variable of `dest` if a condition holds and 0 if not. `branch` is called once and must emit a
    /// branch to the given label that is taken when the condition holds, and that leaves the stack empty.
    void condToBool(mlir::Value dest, llvm::function_ref<void(Label)> branch);

    // ----- Op groups -----
    /// Lowers the ops that compute value hashes, `eco.hash*` and `eco.hashed.*`.
    bool lowerHashOp(mlir::Operation *op, bool &handled);
    /// Lowers the arithmetic and comparisons of the `eco` dialect: `eco.int.*`, `eco.float.*`, `eco.char.*` and
    /// `eco.bool.*`.
    bool lowerScalarOp(mlir::Operation *op, bool &handled);
    /// Lowers the ops of the `arith` dialect. One that is not supported is an error, not left to another group.
    bool lowerArithOp(mlir::Operation *op, bool &handled);
    /// Lowers the ops that box, build and read objects, those that compare two values, some ops on strings, such as
    /// `eco.string.append`, and the ops for debugging and checks.
    bool lowerHeapOp(mlir::Operation *op, bool &handled);

    // Calls and closures
    /// Lowers `eco.call`, `func.call` and the ops that create or apply closures.
    bool lowerCallOp(mlir::Operation *op, bool &handled);
    /// Lowers a call. The operand and result types of a direct call must be those the function declares. A call without
    /// a `callee` applies the closure in its first operand to all the arguments it still takes.
    bool lowerCall(mlir::Operation *op);
    /// Lowers an `eco.papCreate`, which creates a closure. Emits nothing if `isElided` says so.
    bool lowerPapCreate(mlir::Operation *op);
    /// Lowers an `eco.papCreateGroup`, which creates closures that capture each other. All are created before the
    /// fields that refer to one another are set.
    bool lowerPapCreateGroup(mlir::Operation *op);
    /// Lowers the application of a closure, an `eco.papExtend` or an `eco.call` without a `callee`, in the form that
    /// `sitePlan` gives. Emits nothing if `isElided` says so.
    bool lowerPapExtend(mlir::Operation *op);
    /// Lowers an `eco.project.closure`, which reads a value that a closure holds.
    bool lowerProjectClosure(mlir::Operation *op);
    /// Returns how to lower the closure application `op`. The answer is kept in `site_plans`, and the reference is
    /// valid until the function is called for an op it has not seen.
    const closures::SitePlan &sitePlan(mlir::Operation *op);
    /// Returns whether the code for `use`, a use of a closure, reads the closure. False is certain for a closure that
    /// neither captures itself nor is a partial application of one that does. True is also the answer for some uses
    /// that turn out not to read it.
    ///
    /// Among the uses that do not are a callback that a template calls directly and an application that takes
    /// the captures from the operands of the op that created the closure.
    bool readsClosure(mlir::OpOperand &use);
    /// Returns whether `op` is left out because it creates or partly applies a closure that is known not to be read.
    ///
    /// False is not proof that something reads it. Among other cases, that is the answer for an `eco.papExtend` that
    /// cannot be followed back to an `eco.papCreate`, and for a closure that captures itself.
    bool isElided(mlir::Operation *op);
    /// Returns whether `v` can be followed back to an `eco.papCreate` of a closure that captures itself.
    bool traceHasSelf(mlir::Value v);
    /// Pushes `v` converted to the kind `to`, as `convertTop` does.
    void pushAs(mlir::Value v, SsaKind to, mlir::Operation *where);
    /// Replaces the object on top of the stack, which a closure returned or holds, by its value of kind `k`.
    void fromObject(SsaKind k);
    /// Applies `closure` to `args` through one of the entry methods of closures, and pops what it gives into `result`.
    ///
    /// The entry is chosen as EcoToJvmClosures.h describes. `sig` is the signature made from the kinds of `args` and
    /// `result`, and `op` is the op that errors name.
    void emitEntryCall(mlir::Value closure, mlir::ValueRange args, mlir::Value result, const std::string &sig,
                       mlir::Operation *op);
    /// Applies a closure as `emitEntryCall` does. `pushClosure` must push the closure. It is called during this call
    /// only, possibly several times, and must push the same object each time.
    void emitEntryCallOn(const std::function<void()> &pushClosure, mlir::ValueRange args, mlir::Value result,
                         const std::string &sig, mlir::Operation *op);

    // Lists
    /// Lowers the list templates, the `eco.list.*` ops `length`, `reverse`, `concat`, `take` and `drop`, and
    /// `eco.project.closure`.
    bool lowerListOp(mlir::Operation *op, bool &handled);
    /// Expands an `eco.list.filter_map` into a loop that applies the callback to each element, first to last. The op's
    /// first region decides from the callback's result whether to keep something, and only then does the second region
    /// run, to compute what is kept.
    bool lowerFilterMap(mlir::Operation *op);
    /// Returns the function that the template `op` can call for its callback without going through a closure, or null.
    /// The pointer is into `syms` and valid as long as that is.
    ///
    /// The function is the one the op's `callee` names. It must have one result, be neither wide nor a CAF, and take
    /// the op's captures and then `nargs` arguments. `op` has the callback first, then `kernel_operands` operands, then
    /// the captures. It must have at least `1 + kernel_operands` operands, which is not checked.
    const FuncSym *directCallee(mlir::Operation *op, size_t kernel_operands, size_t nargs);
    /// Expands the list template `op` into a loop that calls its callback's function directly, without a closure.
    ///
    /// Sets `done` to false, and emits nothing, if there is no `directCallee`, if `op` is a template this does not
    /// expand (`eco.list.filter_map` and `eco.list.sort_with` among them), or if it lacks the attributes that give the
    /// kinds.
    bool lowerListDirect(mlir::Operation *op, bool &done);
    /// Emits all the instructions of the method and returns true if the function is `List.range` of elm/core. Otherwise
    /// emits nothing and returns false.
    ///
    /// The method calls `ChunkBuilder.range`, which builds a long range from chunks instead of cell by cell. The
    /// function is recognised by its name and its exact body, so one of the same name with another body is not taken.
    /// Setting `ECO_JVM_LIST_RANGE` to `0` in the environment turns this off.
    bool lowerListRangeBody();

    // Arrays and strings
    /// Lowers the array templates, `eco.array.*`: as a loop if there is a `directCallee`, and otherwise as a call of
    /// the kernel function that applies the closure.
    bool lowerArrayOp(mlir::Operation *op, bool &handled);
    /// Expands the array template `op` into a loop that calls `f`, its `directCallee`. `kernel_operands` is as
    /// `arrayDirectShape` gives it.
    bool lowerArrayDirect(mlir::Operation *op, const FuncSym &f, size_t kernel_operands);
    /// Lowers the string templates and `eco.parser.is_sub_char`, which applies its callback to at most one Char. As
    /// for arrays, the function is called directly if there is a `directCallee`, and otherwise a kernel function is
    /// called.
    bool lowerStringTemplateOp(mlir::Operation *op, bool &handled);
    /// Expands `op`, an op of `lowerStringTemplateOp`, into code that calls `f`, its `directCallee`. `kernel_operands`
    /// is as `stringDirectShape` gives it.
    bool lowerStringDirect(mlir::Operation *op, const FuncSym &f, size_t kernel_operands);
    /// Returns whether `use` is the callback of a template that calls the callback's function directly, so that the
    /// closure is not read there. For an `eco.list.filter_map` without the attributes that give the kinds, the answer
    /// is false although its callback may be called directly.
    bool directCallbackUse(mlir::OpOperand &use);

    // Pieces of the template loops
    /// Converts the value on top of the stack from kind `from` to kind `to`, by boxing or unboxing it if exactly one of
    /// them is `Ref`. Two different kinds that are not `Ref` are an error about `where`, except `I32` and `I1`, which
    /// are left as they are.
    void convertTop(SsaKind from, SsaKind to, mlir::Operation *where);
    /// Pushes the head of the list node in `cur`, as the letter `l` (EcoToJvmClosures.h) says: raw, or as an object for
    /// `O`. Unless `l` is `O`, the node must be of the class for elements of that letter.
    void pushHead(Local cur, char l);
    /// Replaces the list node in `cur` by its tail. For a chunk view whose run goes on after its head, this creates a
    /// view.
    void advanceCell(Local cur);
    /// The place that a template's loop has reached in a list.
    ///
    /// A chunk view is a list node whose first elements, its run, are in an array. Asking it for its tail creates
    /// another view if the run goes on after its head, so the reader takes a run's elements from the array itself.
    /// While it is in a run, `i` is less than `end` and `cur` is already the list after the run. The variables `arr`,
    /// `i` and `end` exist only if `chunkArmsEnabled`.
    struct ListReader {
        Local cur;   ///< The rest of the list, after the current run if there is one.
        Local arr;   ///< The array of the current run.
        Local i;     ///< The index in `arr` of the next element.
        Local end;   ///< The index in `arr` after the run's last element.
        Local x;     ///< The element fetched last, held as `letter` says.
        char letter; ///< The letter of the elements (EcoToJvmClosures.h).
    };
    /// Emits the code that starts reading `list`, whose elements are read as the letter `l`, and returns the reader.
    ListReader newListReader(mlir::Value list, char l);
    /// Emits the code that fetches the next element into `r.x`, or branches to `end` if there is none. The run of a
    /// chunk view is read from its array, without creating views, only if the view is of the class for the reader's
    /// letter and `chunkArmsEnabled` is true.
    void fetchElement(ListReader &r, Label end);
    /// Returns whether expanded list templates read the runs of chunk views from their arrays. They do unless
    /// `ECO_JVM_LIST_CHUNK_ARMS` was `0` in the environment at the first call.
    static bool chunkArmsEnabled();
    /// Calls `f` with `captures` and then `args`, leaves the result on the stack and returns its kind.
    ///
    /// Each of `args` is a function that pushes one value, with the kind of that value. All arguments are converted to
    /// the kinds of the parameters of `f`, which must have as many. `f` must have a result and not be wide.
    SsaKind callDirect(const FuncSym &f, mlir::ValueRange captures,
                       const std::vector<std::pair<std::function<void()>, SsaKind>> &args, mlir::Operation *op);

    /// Pushes the Elm String with the contents `text`, which must be as `stringLiteralText` returns it. The empty
    /// String is the shared object `Empty`, and any other is read from a field of `lits`.
    void pushStringLiteral(const std::string &text);

    // ----- Spans -----
    /// The span that a set of cursors moves in, with the variables that the lowering keeps for it.
    ///
    /// A span is a run of bytes, and a cursor is a position in one. On the JVM a cursor is only an int, counted from
    /// the start of the span, so the span's array has to be known from elsewhere. Every cursor is therefore traced to
    /// its root, the `eco.span.alloc` or `eco.span.cursor` that made the first cursor of its set.
    struct SpanRoot {
        mlir::Operation *op = nullptr;  ///< The root. Never null in `span_roots`. The function being converted owns it.
        bool built = false;             ///< Whether the root is an `eco.span.alloc`. Only its span may be written.
        bool has_base = false;          ///< Whether the root is an `eco.span.cursor`, and so `base` is used.
        bool bound = false;             ///< Whether the root has been lowered. The variables exist only then.
        Local array;                    ///< The `byte[]` that holds the span.
        Local base;                     ///< The index in `array` where the span starts.
    };
    /// Finds the root of every cursor in the function, and fills `span_roots` and `cursor_class`.
    ///
    /// Cursors are related through the ops that advance them and through the values that control flow passes on. It is
    /// an error, and the result is false, if a cursor has no root or could have two, or if its span is not of the
    /// family `bytes` with elements `u8`.
    bool analyseCursors();
    /// Lowers the ops on spans of bytes that encoding needs: the `eco.span.*` ops `alloc`, `cursor`, `length`, `write`,
    /// `write_scalar`, `copy` and `finish`, with `eco.string.utf8_width`, `eco.string.utf8_encode`,
    /// `eco.bytes.encoder_width` and `eco.bytes.encoder_write`. It leaves the `eco.span.length` of a String to another
    /// group. The ops that decode bytes are not supported.
    bool lowerSpanOp(mlir::Operation *op, bool &handled);
    /// Returns the root of `cursor`, or records an error about `where` and returns null if the root is not known or
    /// has not been lowered yet. The pointer is into `span_roots`, and stays valid because no root is added or
    /// removed once the body is being lowered.
    SpanRoot *spanRootOf(mlir::Value cursor, mlir::Operation *where);
    /// Pushes the index in the span's array of the position `cursor`, whose root is `root`.
    void pushSpanIndex(mlir::Value cursor, const SpanRoot &root);

    std::vector<SpanRoot> span_roots;                     ///< The spans of the function, in the order of its cursors.
    llvm::DenseMap<mlir::Value, unsigned> cursor_class;    ///< From a cursor to its root's position in `span_roots`.

    // ----- Tag tests -----
    /// Finds the `eco.get_tag` ops that need not be emitted, and puts them into `elided_tags`.
    ///
    /// Those are the ops that have uses, each of them a test whether the tag equals, or does not equal, that of `Empty`
    /// or, if the operand is known to be a list, that of a cell. Such a test can look at the object itself. Projections
    /// that would then be read more than once, or in another block, are removed from `sinkable`, so this must run after
    /// that is filled. Setting `ECO_JVM_TAG_PEEPHOLE` to `0` in the environment turns this off.
    void analyseTagTests();
    /// Lowers an `arith.cmpi` on the result of an op in `elided_tags`, as a test of the object that op reads.
    bool lowerTagTest(mlir::Operation *op, bool &handled);
    llvm::DenseSet<mlir::Operation *> elided_tags;        ///< The `eco.get_tag` ops that are not emitted.

    // ----- List cursors -----
    /// Finds the loops that walk a list and prepares them to do so without creating views of chunks.
    ///
    /// A list that such an `scf.while` carries is held as a position: a node, in the value's own variable, and an index
    /// into the node's run, in a second variable. The index is 0 unless the position is inside the run of a chunk view,
    /// after its first element. Only then is the node alone not the list.
    ///
    /// Fills `list_idx`, `walk_letter`, `cursor_heads` and `cursor_steps`, and removes the ops it takes from
    /// `sinkable`, so it must run after that is filled. Lists used in ways that need a whole list are left alone, and
    /// EcoToJvmListCursor.cpp has the conditions. Setting `ECO_JVM_LIST_CURSOR` to `0` in the environment turns this
    /// off.
    void analyseListCursors();
    /// Lowers the ops in `cursor_heads` and `cursor_steps`.
    bool lowerListCursorOp(mlir::Operation *op, bool &handled);
    /// Stores the index of each of `vals` for the one of `dests` that receives it, if that has an index. The index is 0
    /// for a value that has none.
    void storeCursorIndices(mlir::ValueRange vals, mlir::ValueRange dests);
    /// Turns each result of the `scf.while` `op` that is used and is held as a position into a whole list. Must be
    /// emitted right after the loop.
    void materialiseCursorResults(mlir::Operation *op);
    llvm::DenseMap<mlir::Value, Local> list_idx;          ///< The index of each value held as a position.
    /// From a walked list, as an argument of the loop's after region, to the letter of its elements. The letter is 0 if
    /// it is not known.
    llvm::DenseMap<mlir::Value, char> walk_letter;
    llvm::DenseSet<mlir::Operation *> cursor_heads;       ///< The ops that read the head at a position.
    llvm::DenseSet<mlir::Operation *> cursor_steps;       ///< The ops that take the tail at a position.

    ClassLiterals &lits;                      ///< The literals of the class. Must outlive the converter.
    const SymbolMap &syms;                    ///< The methods of the module's functions. Must outlive the converter.
    const closures::ClosurePlan &plan;        ///< The module's closure classes. Must outlive the converter.
    const equality::EqPlan *eqs;              ///< The typed equality methods, or null. Must outlive the converter.
    llvm::DenseMap<mlir::Operation *, closures::SitePlan> site_plans; ///< The answers of `sitePlan`.
    llvm::DenseMap<mlir::Operation *, bool> elided_memo;             ///< The answers of `isElided`.
    ClassBuilder &cw;                            ///< The class that gets the method. Must outlive the converter.
    const FuncSym &fn;                        ///< The function being converted. Must outlive the converter.
    std::unique_ptr<MethodBuilder> cb_owner;     ///< Owns the method's builder.
    MethodBuilder &cb;                           ///< The builder that `cb_owner` owns.
    llvm::DenseMap<mlir::Value, Local> locals; ///< The variable of each value that has one.
    llvm::DenseSet<mlir::Operation *> sinkable; ///< The projections to mark `jvm.sink`.
    /// Where the jumps and returns of a joinpoint that is being lowered go.
    struct JoinpointLabels {
        Label body;            ///< The start of the body.
        Label exit;            ///< The code after the joinpoint.
        mlir::Block *block;    ///< The body's block, whose arguments a jump sets. Never null. The op owns it.
    };
    llvm::DenseMap<int64_t, JoinpointLabels> joinpoints; ///< By id, the joinpoints around the current position.
    std::string error;                        ///< The first error, or empty.
    int outline_level = 0;                    ///< The level given to `setOutline`.
    OutlineState *outline_state = nullptr;    ///< The state given to `setOutline`, or null. The caller owns it.
    size_t inline_templates = 0;
    size_t outlined_templates = 0;
    /// Replaces the list template `op` by a call of a helper method, if `setOutline` asks for that and `op` allows it.
    /// The helper is made if no equal instance has one, and always for an `eco.list.filter_map`. If `op` is not
    /// replaced, sets `done` to false.
    bool outlineTemplate(mlir::Operation *op, bool &done);
};

/// Splits `s` into pieces that each take at most `max` bytes in the JVM's modified UTF-8. That is the form in which a
/// class file holds text, in constants of at most 65,535 bytes. `s` must be UTF-8, in which a surrogate may also be
/// encoded, in three bytes.
///
/// Characters are not divided, so a piece can be larger than `max` if one character is. Joined together the pieces give
/// `s`. For an empty `s` the result is one empty piece.
std::vector<std::string> splitUtf8(llvm::StringRef s, size_t max);

/// Returns the text of an `eco.string_literal`, whose `value` attribute is `raw`, as UTF-8 in which a surrogate may
/// also be encoded, in three bytes.
///
/// That is `raw` itself if it already has that form. Otherwise it is the string that the native compiler makes of the
/// same bytes: a lead byte takes as many of the bytes after it as it calls for, whatever they are, or those that are
/// left if there are fewer, and a byte that cannot lead becomes U+FFFD. In that second case the result is
/// `std::nullopt` if the string has an unpaired surrogate.
std::optional<std::string> stringLiteralText(llvm::StringRef raw);

/// Returns the shape of the array template named `op_name`, or two zeros if it is not one. The first number is how many
/// operands the op has between its callback and the callback's captures. The second is how many arguments the op gives
/// the callback, after the captures.
std::pair<size_t, size_t> arrayDirectShape(llvm::StringRef op_name);
/// Returns the shape of a string template or `eco.parser.is_sub_char`, in the form that `arrayDirectShape` uses, or two
/// zeros for any other op.
std::pair<size_t, size_t> stringDirectShape(llvm::StringRef op_name);

/// Returns whether `fuseUncons` does anything. It does unless `ECO_UNCONS_FUSION` was `0` in the environment at the
/// first call.
bool unconsFusionEnabled();
/// Rewrites calls of `String.uncons` in `module`, an eco module that has not been converted yet, so that they build
/// neither the `Maybe` nor the tuple. Returns the number of calls rewritten.
///
/// Only a call is rewritten whose result is used in no other way than to test which `Maybe` it is and to read the
/// Char and the rest. If its String comes from a call of `String.dropLeft` that has no other use, that call is
/// removed as well. So is a call of any other function that computes its result in the same way, and other effects of
/// that function, such as a `Debug.log`, are then lost. The kernel functions that the new code calls are declared in
/// the module where they are missing. If `ECO_UNCONS_FUSION` is set to anything but `0` or an empty string, a line of
/// counts is written to standard error.
unsigned fuseUncons(mlir::ModuleOp module);
/// Removes tuples that are built only to be taken apart from `module`, an eco module that has not been converted yet.
/// Returns the number of tuples removed.
///
/// A pair or triple is removed if it is built inside an `scf.while`, all its parts are `!eco.value`, and it is used,
/// but only by projections, which are replaced by the parts. A loop that matches on several lists at once then walks
/// each of them in the open, where the lowering of list walks can find it. Nothing is done if `ECO_JVM_TUPLE_FORWARD`
/// was `0` in the environment at the first call.
unsigned forwardTupleProjections(mlir::ModuleOp module);

/// Returns a hint for the message that the op named `op_name` is not supported, or an empty string if there is none.
///
/// The hint is a setting of the compiler, such as `repr.taggedUnions=false`, or a short remark. It is chosen by the
/// op's name alone: a setting may not be the only source of the op, and a remark does not prove that no setting removes
/// it. Whether the op is supported is not checked.
std::string profileHintFor(llvm::StringRef op_name);

} // namespace eco::jvm

#endif // ECO_JVM_ECOTOJVMFUNCTION_H
