//===- Passes.h - Eco dialect lowering passes -----------------------------===//
//
// A program is lowered from the Eco dialect to the LLVM dialect by a sequence of passes, and the code that builds the
// sequence should not need the passes' classes. This header declares factory functions instead, each returning a new
// pass to add to a pass manager.
//
// A pass usually relies on what other passes have done or have not done yet, so the order matters. The builders in
// `EcoPipeline.h` fix it. A factory's comment here says only what its own pass needs from the order. The factories are
// grouped roughly by stage and are not in running order: a comment that says when its pass runs overrides the grouping.
//
// Some ideas recur below. The nursery is the part of the heap where new objects are normally allocated. A GC point is a
// place where a garbage collection may run and move objects. A gc-leaf function is one marked as never reaching a GC
// point. A marker is a call to a function that is declared but has no body anywhere, such as `__eco_list_tail_inline`:
// the backend replaces the call with code. A joinpoint (`eco.joinpoint`) is a local label with arguments, and an
// `eco.jump` to it from inside its own body makes a loop. A span op is a low-level op, such as those named
// `eco.span.*`, that works on the contents of Bytes, Strings, arrays or lists.
//
// The header also declares the name prefixes of the functions generated for closures, by which other code recognises
// them, and the type converter from Eco to LLVM types.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_PASSES_H
#define ECO_PASSES_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Support/LogicalResult.h"

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace mlir {
namespace func {
class FuncOp;
} // namespace func
class ModuleOp;
class Pass;
class TypeConverter;
class MLIRContext;
} // namespace mlir

namespace eco::symscan {
struct ProgramScan;
}

namespace eco {

//===----------------------------------------------------------------------===//
// Closure wrapper names
//===----------------------------------------------------------------------===//

/// The name prefix of closure wrappers. A closure wrapper is an internal function that takes a closure's arguments as
/// one array, converts them to the parameter types of a target function, and calls it.
///
/// The full name is `__closure_wrapper_[typed_]<target>[_ri|_rf|_rc]`, where `typed_` means that the array holds Int,
/// Float and Char arguments raw, not boxed, and the suffix stands for a raw Int, Float or Char result. The lowering
/// of closures makes these functions and refers to them only from evaluator descriptors, the constants named
/// `__eco_evaldesc_*` that closures point to. Names that start with `__` are reserved for generated code, so no Elm
/// function has one.
inline constexpr llvm::StringLiteral kClosureWrapperPrefix = "__closure_wrapper_";
/// The name prefix of saturated-call entries. A saturated-call entry is an internal function that takes a closure and
/// the last N arguments of a target function, loads the other arguments from the closure, and calls the target.
///
/// The full name is `__closure_sat_<target>_n<N>[_ri|_rf|_rc]`, with the suffixes of `kClosureWrapperPrefix`. These
/// functions too are referred to only from evaluator descriptors.
inline constexpr llvm::StringLiteral kClosureSatEntryPrefix = "__closure_sat_";

/// Returns whether `name` starts with `kClosureWrapperPrefix` or `kClosureSatEntryPrefix`.
inline bool isClosureWrapperName(llvm::StringRef name) {
    return name.starts_with(kClosureWrapperPrefix) || name.starts_with(kClosureSatEntryPrefix);
}

//===----------------------------------------------------------------------===//
// Pass Declarations
//===----------------------------------------------------------------------===//

// ========== Stage 1: Eco -> Eco transformations ==========

/// Creates a pass that fails on any reference-counting op (`eco.incref`, `eco.decref`, `eco.decref_shallow`,
/// `eco.free`, `eco.reset`, `eco.reset_ref`), emitting an error at each one. It removes nothing, despite its name:
/// memory is managed by a tracing collector, so the presence of such an op is an error.
std::unique_ptr<mlir::Pass> createRCEliminationPass();

/// Creates a pass that applies `eco::densifyTypeIds` to the module: each stable type key outside the module's
/// `eco.type_table` becomes the index of its table entry. A stable type key is a number that identifies a type by a
/// hash of its layout, whatever other types the program has. The pass changes nothing when the table lists no keys, and
/// fails when that function fails.
///
/// It must run before every pass that reads type ids, and before any canonicalization, which could merge a constant
/// marked as a key with an unmarked one of the same value.
std::unique_ptr<mlir::Pass> createEcoDensifyTypeIdsPass();

/// Creates a pass that applies `eco::lowerTypeDescsToTable` to the module: its `eco.type_desc` ops, one for each type,
/// are replaced by the equivalent `eco.type_table`, and each use of one by an index into the table. The pass changes
/// nothing in a module without descriptors, and fails when that function fails.
///
/// The pass is a fallback, used when `EcoPipelineOptions::typeDescsTable` is set, and then runs before the pass from
/// `createEcoDensifyTypeIdsPass`. Without it, the pass from `createEcoToLLVMPass` lowers the descriptors itself.
std::unique_ptr<mlir::Pass> createEcoTypeDescsToTablePass();

/// Creates a pass that fails if a direct `eco.call` names a function for which the module body has no `func.func`,
/// whether a definition or a declaration. It checks names only, not signatures, and inserts no declarations.
std::unique_ptr<mlir::Pass> createUndefinedFunctionPass();

/// Creates a pass that checks closure captures and fails on a violation. The captured values of each
/// closure checked here become the leading arguments of the function it names, and a lambda must capture any value it
/// uses from outside itself. There are two checks:
///
/// 1. For each `eco.papCreate`, and each closure of an `eco.papCreateGroup`, the number of captures and the types of
///    the captured operands fit the leading parameters of the named function. In a group, a capture of another closure
///    of the group is not checked. Nor is a closure whose function is not a `func.func` of the module.
/// 2. A `func.func` whose name contains `_lambda_` uses no SSA value from outside itself.
///
/// The pass must run before the one from `createEcoPAPSimplifyPass`, which rewrites the closure ops. It does nothing
/// unless built with `ECO_LOWERING_VALIDATION`.
std::unique_ptr<mlir::Pass> createCheckEcoClosureCapturesPass();

/// Creates a pass that removes closures built only to be applied. An `eco.papExtend` applies a closure to further
/// arguments; it is saturated when the closure then has all the arguments it needs.
///
/// An `eco.papCreate` whose every use is as the closure that a saturated extend applies is replaced by direct calls, if
/// the function it names is in the module and does not take its arguments as one array. Within limits on the number of
/// arguments, an extend of an extend is fused into one, and an unsaturated extend of a create is fused into the create,
/// where the first closure has no other use. A first extend that is known to be saturated is a call, and is not fused.
/// An unsaturated extend without uses is erased, and so is a create without uses. Only the fusion of two extends
/// applies when an extend does not state how many arguments its closure still needs. A create whose closure captures
/// itself is never rewritten.
std::unique_ptr<mlir::Pass> createEcoPAPSimplifyPass();

/// Creates a pass that rewrites a `compare` whose `Order` result is used only by one case, with an alternative for each
/// of `LT`, `EQ` and `GT`, into direct comparisons feeding nested Bool cases, so that the `Order` value is never built.
/// A case with an aggregate result is left as it is.
///
/// It may insert a declaration of `Elm_Kernel_Utils_cmp3`, so it must run before the pass from
/// `createUndefinedFunctionPass`. Setting `ECO_CMPCASE=0` makes it do nothing.
std::unique_ptr<mlir::Pass> createEcoCompareCaseRewritePass();

/// Creates a pass that rewrites a `String.uncons` call so that its `Maybe` and tuple are never built. It does so only
/// where every use of the result is an `eco.get_tag` compared with 0 for equality or inequality, or a projection of
/// the character or the rest. A result matched by an `eco.case`, for example, is left as it is.
///
/// Where the String is stored flat, the first character is read inline, and a rest that is not empty is built by an
/// `eco.string.rest_view`. The other cases call `eco_string_uncons_char` and `eco_string_uncons_rest`.
///
/// It declares those two functions, so it must run before the pass from `createUndefinedFunctionPass`. Setting
/// `ECO_UNCONS_FUSION=0` makes it do nothing.
std::unique_ptr<mlir::Pass> createEcoUnconsFusionPass();

// ========== Stage 2: Eco -> Standard MLIR (scf), and rewrites on that form ==========
// Eligible `eco.case` ops become scf ops. No cf op is produced here: the first passes to create them are EcoToLLVM and
// EcoTailConversions, in Stage 3.

/// Creates a pass that labels some of the joinpoints that are loops. It changes no control flow, despite its
/// name.
///
/// A joinpoint gets the unit attribute `scf_candidate` when its body jumps back to it, its continuation starts with a
/// jump to it, and its body either holds exactly one `eco.return` or dispatches on an `eco.case` that has both an
/// alternative that returns and one that jumps back. In the case of a dispatch it gets `scf_case_loop` as well.
///
/// No joinpoint of a module that passes verification has such a dispatch, because each alternative of an `eco.case`
/// must end in `eco.yield`, so the pass never adds `scf_case_loop` to a verified module. A jump is matched to a
/// joinpoint by the id alone, so no joinpoint may have the same id as one nested in it.
std::unique_ptr<mlir::Pass> createJoinpointNormalizationPass();

/// Creates a pass that lowers eligible `eco.case` ops to `scf.if` or `scf.index_switch`, and eligible `eco.joinpoint`
/// ops to `scf.while`. A joinpoint is eligible only with both labels of the pass from
/// `createJoinpointNormalizationPass`, which must therefore run first, but which never adds one of the two to a
/// verified module. Ops that are not eligible are left as they are.
std::unique_ptr<mlir::Pass> createEcoControlFlowToSCFPass();

struct PartProducts;

/// Creates a pass that rewrites code that builds a list one cons at a time. The rewritten code pushes each element on
/// the runtime's list scratch stack and builds the list with one call at the end, which can produce chunks (runs of
/// elements in one object) instead of a cell for each element.
///
/// It rewrites two forms: `scf.while` loops that accumulate a list, and functions that cons onto the result of a call
/// to themselves. It finds the first only in scf form, so it must run after the pass from
/// `createEcoControlFlowToSCFPass`. It does nothing unless a `func.func` of the module carries `eco.list_chunks`.
///
/// Each function is decided from its own body. One of the second form is split in two: a function that pushes the elements, and
/// one of the old name that calls it and builds the list, so nothing that uses the function changes.
///
/// `listChunks` says that a `func.func` of the program carries the attribute, for a module that is one part of a program.
std::unique_ptr<mlir::Pass> createEcoListTemplatePass(bool listChunks = false);

/// Returns whether an unused call of the constant `f`, which must have a body, can be erased. The pass from
/// `createEcoFoldProjectPass` asks this of functions marked `eco.caf_memo`; it takes the answer from `eco.caf_pure` for a
/// function that is only declared.
bool isPureCafBody(mlir::func::FuncOp f);

/// Creates a pass that expands high-level ops on arrays, Strings and lists into inline code, usually loops. They are
/// the `eco.array.*`, `eco.string.*` and `eco.list.*` ops that take a callback, such as `map` and `foldl`;
/// `eco.parser.is_sub_char`, which tests one character; `eco.string.reverse`; and the list ops `length`, `reverse`,
/// `append`, `concat`, `take` and `drop`. An `eco.list.append` without a `kind` attribute is left as it is. One with
/// it usually becomes a call of a private function that holds the expansion for that kind.
///
/// The expansion contains span ops and `eco.call` ops, so the pass must run before the passes from
/// `createEcoMarkGCLeafCallsPass`, `createEcoGCPreparePass` and `createSpanToLLVMPass`.
///
/// `shortFoldr` makes `eco.list.foldr` hold the elements of a list of fewer than four in SSA values, so that it makes no
/// temporary list for them. The code is longer.
std::unique_ptr<mlir::Pass> createEcoSpanTemplatePass(bool shortFoldr = false);

// ---------- The memory passes ----------
//
// Four passes that make a program allocate less in the heap, for a whole program compiled ahead of time
// (`EcoPipelineOptions::memory`). With `report`, each prints one line of counts on stderr.

/// Creates a pass that joins a list op, such as `eco.list.map`, with the only consumer of its result, so that the list
/// between them is never made. It adds functions named `<caller>$fused<n>`.
///
/// It must run after the pass from `createEcoListTemplatePass`, and before the ones from `createEcoOwnerTokensPass` and
/// `createEcoSpanTemplatePass`.
std::unique_ptr<mlir::Pass> createEcoListFusionPass(bool report = false);

/// Creates a pass that replaces calls of `Array.set`, `Array.push` and `Dict.insert` by calls of the functions in
/// allocator/OwnerTokens.cpp, which write in place where nothing else refers to what they change. It adds a call of
/// `eco_token_share` wherever a second reference to such an array or dictionary may arise.
///
/// It must run after the pass from `createEcoListTemplatePass` and before the one from `createEcoSpanTemplatePass`, while
/// the ops with a callback still name their function. No later pass may add a reference to an array or dictionary.
std::unique_ptr<mlir::Pass> createEcoOwnerTokensPass(bool report = false);

/// Creates a pass that puts `eco_scope_begin` and `eco_scope_end` around calls and loop iterations whose allocations are
/// all dead at their end, and `eco_scope_constant` in the functions that compute top-level constants. The backend expands
/// the first two (`expandScopes` in EcoBackend.cpp) into code that frees those allocations (allocator/Scopes.hpp).
///
/// It must run after the pass from `createEcoSpanTemplatePass`, so that it sees all loops, and before the one from
/// `createEcoMarkGCLeafCallsPass`.
std::unique_ptr<mlir::Pass> createEcoScopesPass(bool report = false);

/// Creates a pass that marks `eco.on_stack` the allocations that may be on the object stack (allocator/ObjectStack.hpp),
/// and adds markers that save and restore the stack's pointer around their use. It clones functions, as `<name>$stack`,
/// whose result may be on the stack for only some of their callers. It does nothing in a module without a `main`.
///
/// It must run after every pass that adds or moves uses of objects, and before the one from `createEcoGCPreparePass`,
/// which leaves marked ops out of its allocation groups. `createEcoStackObjectsLowerPass` must follow.
std::unique_ptr<mlir::Pass> createEcoStackObjectsPass(bool report = false);

/// Creates the pass that expands the markers of the one above. It must run right after the one from
/// `createEcoToLLVMPass`, which adds a marker for each allocation. It does nothing in a module without markers.
std::unique_ptr<mlir::Pass> createEcoStackObjectsLowerPass();

/// The name of the private function that holds the expansion of `eco.list.append` for an element kind, without the kind, which
/// ends it. The program has at most one for each kind.
inline constexpr const char kListAppendHelper[] = "__eco_list_append_k";

/// Creates the first of two passes that measure how well GC freedom could be decided early, on Eco ops. It records on
/// the module which functions it finds unable to reach a collection, for the pass from
/// `createEcoEarlyGcFreeCensusReportPass`. No other pass reads the record.
///
/// It must run before the pass from `createEcoSpanTemplatePass`, because it stands for a decision that pass would use.
/// It does nothing unless `ECO_GCFREE_CENSUS` is set to a non-empty value other than `0`.
std::unique_ptr<mlir::Pass> createEcoEarlyGcFreeCensusPass();
/// Creates a pass that compares the record left by the pass from `createEcoEarlyGcFreeCensusPass` with the stamps made
/// by the one from `createEcoGcFreePropagationPass`, prints the result to stderr, and removes the record. It must run
/// after both, changes no function, and does nothing when there is no record.
std::unique_ptr<mlir::Pass> createEcoEarlyGcFreeCensusReportPass();

/// Creates a pass that rewrites `scf.while` loops that walk a list so that they step a cursor, which is a list node and
/// an index into it, instead of taking the list's tail. Taking the tail inside a chunk allocates; stepping does not.
/// After the loop, each final position that is still used is turned back into a list, which may allocate.
///
/// It runs on LLVM-dialect functions, after the pass from `createEcoToLLVMPass` and before the one from
/// `createEcoTailConversionsPass`. It does nothing unless the module declares the marker `__eco_list_tail_inline`.
std::unique_ptr<mlir::Pass> createEcoListCursorPass();

/// Creates a module pass that answers field and tag reads without reading the object, and then erases dead ops.
/// Functions are processed in parallel chunks. In each function:
///
/// - An `eco.project.*` whose operand is defined directly by an `eco.construct.*` becomes the constructed field's
///   operand if the types are equal, and an `eco.get_tag` of an `eco.construct.custom` becomes the constant tag. List
///   heads and tails are folded only when `ECO_MLIR_FOLD_LIST` is set to a non-empty value other than `0`.
/// - Where the branches of an `scf.if` or `scf.index_switch` yield custom values of known tag that are only read
///   afterwards, the branches yield the tag and the fields instead.
/// - Ops without uses or side effects are erased, and so are unused calls of a constant (a function marked
///   `eco.caf_memo`) whose body has no op with a region and no side effects. How its blocks end is not examined, so
///   it may end in a crash or loop through branches.
///
/// It must run before the pass from `createEcoGCPreparePass`. Setting `ECO_MLIR_FOLD=0` makes this pass do nothing; it
/// does not stop the ops' own fold hooks.
std::unique_ptr<mlir::Pass> createEcoFoldProjectPass();

// ========== Stage 2.5: GC Preparation (before LLVM lowering) ==========

/// Creates a pass that records on calls that their callee cannot run a collection. Each direct, non-musttail `eco.call`
/// of a kernel function whose `func.func` carries both `is_kernel` and `eco.gc_leaf` gets the unit attribute
/// `eco.callee_gc_leaf`.
///
/// The passes from `createSpanToLLVMPass` and `createEcoGCPreparePass` read the attribute, the second only for a census
/// it prints on request. The pass stamps nothing when `ECO_KERNEL_GCLEAF=0` or `ECO_GCLEAF_MARK=0`. It must run after
/// every pass that can add a kernel declaration or a kernel call, and before the two that read the attribute.
std::unique_ptr<mlir::Pass> createEcoMarkGCLeafCallsPass();

/// Creates a pass that marks which allocations may be made together, and withdraws the permission to treat calls as
/// pure.
///
/// A group is a run of adjacent allocations of Strings (`eco.allocate_string`), list cells, tuples, records, or custom
/// values without a `hash_slot`. Any other op ends it, and so does an allocation that uses the result of a member or
/// would bring the group to 32 KiB. The first member gets `eco.gc_group_size`, the number of members, and each later
/// one `eco.gc_group_member`. One of these allocations that is not combined is a group of one. By default that includes
/// adjacent allocations that can all be made inline. Some other allocations, such as `eco.box`, are always groups of
/// one. The closure ops `eco.papCreate` and `eco.papExtend` get neither attribute.
///
/// The pass also strips `eco.cse_safe`, the attribute that lets a call be merged or erased as pure, from each
/// `eco.call` in a `func.func` of the module. No later pass may rely on it. The pass computes no GC roots: roots,
/// statepoints and stack maps come from LLVM's RewriteStatepointsForGC.
///
/// It must run after all Eco to Eco rewrites and after the lowering to scf, and before the pass from
/// `createEcoToLLVMPass`, which reads the group attributes.
std::unique_ptr<mlir::Pass> createEcoGCPreparePass();

/// Creates a pass on `func.func` that fails if an `eco.call` still carries `eco.cse_safe`, which the pass from
/// `createEcoGCPreparePass` strips. It must run directly after that pass. It checks nothing about liveness, despite its
/// name, and does nothing unless built with `ECO_LOWERING_VALIDATION`.
std::unique_ptr<mlir::Pass> createEcoGCLivenessAuditPass();

// ========== Stage 3: Eco -> LLVM Dialect ==========

/// Creates the pass that lowers `func.func` functions, the Eco ops in them and the module-level Eco ops to the LLVM
/// dialect. An `eco.case` inside an `scf.if`, `scf.index_switch` or `scf.while` is an exception, and is not lowered.
/// The scf, cf and arith ops that remain are for the pass from `createEcoTailConversionsPass`.
///
/// Span ops must already have been lowered by the pass from `createSpanToLLVMPass`. The pass fails on a tuple, record
/// or other aggregate held as an SSA value that contains an `!eco.value` and is a function argument or result, a block
/// argument, or a result of an op with regions. That check comes before any change, but a later failure can leave the
/// module partly converted.
///
/// `part` is not null when the module is one part of a program and outlives the pass. What depends on the whole program is
/// then left out and described in `*part`, for `linkProgramParts` to add: the saturated-call entries, the table of type
/// descriptors, `__eco_init_globals` and `__eco_program_info`. A function of another part must be declared with its type,
/// and with `eco.caf_memo` if it carries that. The attribute `eco.list_chunks` must be on the module if any function of the
/// program carries it.
std::unique_ptr<mlir::Pass> createEcoToLLVMPass(PartProducts *part = nullptr);

/// What the pass from `createEcoToLLVMPass` leaves for `linkProgramParts` to make when it lowers one part of a program.
struct PartProducts {
    /// An evaluator descriptor of the part, whose saturated-call entries are all null.
    struct Descriptor {
        std::string name;       ///< The symbol of the descriptor.
        std::string generic;    ///< The symbol of its generic entry.
        std::string target;     ///< The function that a saturated call reaches.
        int64_t arity = 0;      ///< The stage arity.
        uint64_t kinds = 0;     ///< The kinds of the parameters, 2 bits each.
        uint8_t resultKind = 0; ///< The kind of the result.
        /// Returns whether all fields are equal.
        bool operator==(const Descriptor &o) const {
            return name == o.name && generic == o.generic && target == o.target && arity == o.arity && kinds == o.kinds &&
                   resultKind == o.resultKind;
        }
    };
    /// A type descriptor of the part, with the key that orders the program's table of them.
    struct TypeDesc {
        std::pair<uint64_t, uint64_t> key;
        std::string name;
    };
    std::vector<Descriptor> descriptors;
    llvm::StringMap<unsigned> leastCaptured; ///< For each lambda, the fewest captures that the part gives it.
    std::vector<TypeDesc> typeDescs;
    bool hasMain = false;                   ///< Whether the part defines or declares `main`.
    uint32_t flagsType = 0xFFFFFFFFu;       ///< The type id in `eco.flags_type` of `main`, or this value for none.
    std::string flagsDesc;                  ///< The descriptor symbol in `eco.flags_type` of `main`, or empty.
};

/// Adds to `module`, which holds the lowered parts of a program spliced together, what their lowering left out. `parts` are
/// their products, in the order of the parts. Afterwards the module has what the pass from `createEcoToLLVMPass` would have
/// made of the whole program, although top-level ops may be in another order.
///
/// Returns failure, with a diagnostic, if two parts disagree about a descriptor. The module is then changed only in part.
///
/// `scan` must have the scans of the symbols of the parts. Those of what is added here are added to it.
llvm::LogicalResult linkProgramParts(mlir::ModuleOp module, llvm::ArrayRef<PartProducts> parts, symscan::ProgramScan &scan);

/// Creates a pass that inserts a call of `eco_validate_nursery_hptr_bits` in front of each LLVM store of an i64 that is
/// tagged `eco.boxed_slot`. Some lowerings put that tag on their direct stores of a boxed value, such as those into an
/// array or a new list cell. The stores of captured values into a new closure are not tagged, so they are not checked.
///
/// With a runtime built with `ECO_HEAP_VALIDATE`, a stale value, one that points into a free part of the nursery, then
/// aborts the program at the store and not at some later read. With any other runtime the call does nothing. The pass
/// must run after the one from `createEcoToLLVMPass`, while the stores still carry the tag. It does nothing unless
/// built with `ECO_LOWERING_VALIDATION`.
std::unique_ptr<mlir::Pass> createEcoBoxedStoreVerifyPass();

// ========== Span Lowering (before EcoToLLVM) ==========

/// Creates the pass that lowers the span ops, which read and write the contents of Bytes, Strings, arrays and list
/// chunks through a cursor, to the LLVM dialect. They are the `eco.span.*` ops, `eco.string.utf8_*`,
/// `eco.bytes.encoder_*`, and a few ops that inspect or build Strings and list nodes. They become inline LLVM ops and
/// calls of runtime functions.
///
/// A cursor over Bytes or a String becomes an LLVM struct of two raw pointers. A collection can move the buffer they
/// point into, so a cursor that is live across an op that may collect is first derived again from its buffer. A cursor
/// over an array or a list chunk becomes a struct of two integers and needs no such care.
std::unique_ptr<mlir::Pass> createSpanToLLVMPass();

// ========== Tail Conversions (post-EcoToLLVM) ==========

/// Creates a module pass that converts the scf, arith and cf ops left in LLVM-dialect functions: it lowers scf to
/// cf, then arith and cf to LLVM, and reconciles unrealized casts. It works on chunks of functions in parallel.
/// `cf.assert` is not converted and is left in place; no pass declared here creates one.
std::unique_ptr<mlir::Pass> createEcoTailConversionsPass();

/// Creates a pass that plans capacity hoisting, in which a caller checks once that the nursery has room for what its
/// callees allocate, and the callees do not check.
///
/// It stamps each defined LLVM-dialect function with its part of the plan as `eco-cap-*` passthrough attributes, and
/// records the settings of the plan in the module flag `eco-cap-plan`. Only a function that is local, cannot be
/// replaced at link time, and does not have its address taken can be freed of its checks. With `closedWorld`, every
/// function not in `roots` counts as local, whatever its linkage, on the assumption that it will be made internal.
/// Without it, only functions with Internal or Private linkage do, and `roots` is not used. `roots` holds the MLIR
/// names of the externally visible entry points.
///
/// It must run after every pass that adds calls. It changes nothing when the module already has a plan, or when
/// `ECO_ALLOC_HOIST` or `ECO_GCFREE_LEAF` is `0` (off) or `c` (census only). It fails on `eco-cap-*` attributes in a
/// module without a plan, and on a definition that is already marked gc-leaf unless its name is one trusted to be.
///
/// `scan` is where it finds, or else leaves, the scan of the module (`symscan::scanOnce`). If null, it makes its own.
std::unique_ptr<mlir::Pass> createEcoCapHoistPlanPass(bool closedWorld, std::vector<std::string> roots,
                                                     std::shared_ptr<symscan::ProgramScan> scan = nullptr);

/// Creates a pass that puts the passthrough attribute `gc-leaf-function` on each LLVM-dialect definition that it finds
/// unable to reach a collection, judged as the code will be once the backend has expanded the markers. It records the
/// settings it used in the module flag `eco-gcfree-plan`.
///
/// It reads `eco-cap-covered`, so it must run after the pass from `createEcoCapHoistPlanPass`. It must be the last pass
/// that changes LLVM-dialect bodies, because a later change could make a stamp false. It changes nothing when the
/// module already has the flag, when `ECO_GCFREE_LEAF` is `0` (off) or `c` (census only), or when `ECO_GCFREE_MLIR` is
/// `0`. Among the things it fails on are a definition already marked gc-leaf whose name is not one trusted to be, and a
/// capacity-hoisting plan that is malformed, or missing although a function has `eco-cap-covered`.
///
/// `scan` is where it finds, or else leaves, the scan of the module (`symscan::scanOnce`). If null, it makes its own.
std::unique_ptr<mlir::Pass> createEcoGcFreePropagationPass(std::shared_ptr<symscan::ProgramScan> scan = nullptr);

/// Creates a pass that erases unreachable symbols and gives Internal linkage to definitions that only the module itself
/// uses. It is for closed-world output, where nothing outside the module refers to a symbol that is not in `roots`.
///
/// It erases every top-level symbol that is not reachable from `roots` or from a top-level op that is not a symbol. The
/// functions and globals it keeps that are defined with External linkage, other than the roots, get Internal linkage.
/// It records the module flag `eco-reach`. `roots` holds MLIR names, and a name that is not in the module is ignored.
/// The pass changes nothing when none of the roots is in the module. It fails, before changing anything, on a reachable
/// definition with a linkage other than External, Internal or Private, or with a visibility other than the default.
///
/// `scan` is where it finds, or else leaves, the scan of the module (`symscan::scanOnce`). If null, it makes its own.
std::unique_ptr<mlir::Pass> createEcoReachabilityPass(std::vector<std::string> roots,
                                                     std::shared_ptr<symscan::ProgramScan> scan = nullptr);

//===----------------------------------------------------------------------===//
// Type Converter
//===----------------------------------------------------------------------===//

/// Creates the type converter from Eco types to LLVM types. `!eco.value` becomes `ptr addrspace(1)`, the type of
/// the pointers that Eco's GC strategy for LLVM tracks. `ctx` must not be null and must outlive the converter.
std::unique_ptr<mlir::TypeConverter> createEcoToLLVMTypeConverter(mlir::MLIRContext *ctx);

//===----------------------------------------------------------------------===//
// Pass Registration
//===----------------------------------------------------------------------===//

/// Registers the pass from `createEcoToLLVMPass` with MLIR's global pass registry, under the name `eco-to-llvm`. It
/// registers no other pass declared here.
void registerEcoPasses();

} // namespace eco

#endif // ECO_PASSES_H
