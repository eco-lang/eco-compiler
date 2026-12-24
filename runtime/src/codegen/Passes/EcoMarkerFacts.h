//===- EcoMarkerFacts.h - The marker table (may-GC / leafness facts) -------===//
//
// Several passes must agree on whether a call can reach a garbage collection,
// and for some callees the declaration does not give the answer. This header
// holds those answers as one table that all of them read.
//
// The declaration's answer is the attribute gc-leaf (`gc-leaf-function`), which
// says that a function never reaches a collection. A call to such a function
// needs no statepoint, which is a call prepared so that the collector can find
// and update the caller's heap pointers. LLVM's RewriteStatepointsForGC pass,
// RS4GC for short, makes the statepoints.
//
// The attribute can mislead on a marker. A marker is an `__eco_*` function that
// is declared, never defined, and stands for inline code: the LLVM backend
// replaces each call to it with that code. What matters is therefore what the
// code does, and the attribute may say otherwise in either direction. Most
// markers are replaced before RS4GC. The exceptions are the cast barriers
// `__eco_slot_to_hptr`, `__eco_hptr_to_slot` and `__eco_hptr_to_raw`, which
// become plain casts after it. The table also covers a few runtime functions
// that are not markers.
//
// The answer depends on how far the replacement has got, so the table has two
// views of a callee.
//
// The hoisting view (`hoistView`) is for capacity hoisting, which replaces the
// nursery checks of several allocations with one earlier check that reserves
// room, called headroom, for all of them. That is valid only if nothing between
// the check and the allocations can collect or use up the headroom. Hoisting
// runs when many markers have been replaced, but not, among others,
// `__eco_alloc_inline`, `__eco_alloc_inline_dyn`, `__eco_sat_begin` and
// `__eco_sat_end`. `EcoCapHoistPlan` plans it in MLIR, before any marker is
// replaced, and reads this view to classify calls as they will be when hoisting
// runs.
//
// The final view (`finalView`) is how a call counts once every replacement that
// precedes RS4GC has been made. `EcoGcFreePropagation` reads it to decide which
// generated functions can be marked gc-leaf.
//
// The other functions here answer narrower questions about a name. Among them,
// `expansionCalleeLeaf` states, for the functions it lists, whether a
// declaration must be gc-leaf after the replacement. Capacity hoisting and the
// marking of generated functions as gc-leaf can check declarations against it in
// the LLVM backend.
//
// The table mirrors code elsewhere: the expansions in `EcoBackend.cpp` and the
// behaviour of the runtime functions. Nothing ties them together at compile
// time, so a change that alters whether an expansion can collect needs a change
// here.
//
//===----------------------------------------------------------------------===//
#ifndef ECO_MARKER_FACTS_H
#define ECO_MARKER_FACTS_H

#include "llvm/ADT/StringRef.h"

namespace eco::markers {

/// How the hoisting view classifies a direct call.
///
/// `Leaf` means that the call cannot collect, and `NotLeaf` that it is taken to
/// be able to. `FromDecl` means that the table does not decide, and the callee
/// itself does: whether it is gc-leaf, a libm function, or a function defined in
/// the module.
enum class Hoist { FromDecl, Leaf, NotLeaf };

/// Returns whether `c` is a list-cursor marker: a name that starts with
/// `__eco_list_cur`, or one of the two `__eco_list_step_*_inline` markers.
///
/// `EcoListCursor` declares these markers without gc-leaf, but they expand into
/// code that cannot collect, so both views treat them as leaf.
/// `eco_list_pos_view`, a runtime function that the pass also inserts calls to,
/// is not one of them: it allocates a chunk view when its index is not 0, and so
/// can collect.
inline bool isCursorMarker(llvm::StringRef c) {
    return c.starts_with("__eco_list_cur") ||
           c == "__eco_list_step_node_inline" ||
           c == "__eco_list_step_idx_inline";
}

/// Returns whether `c` is one of ten listed runtime functions that work on a
/// scratch stack outside the Elm heap and cannot collect.
///
/// They work on three stacks: the list scratch stack, the String unit scratch
/// and the stack of a String's leaves. `EcoListTemplate` and `EcoSpanTemplate`
/// declare the ones they use without gc-leaf. The LLVM backend adds the
/// attribute before capacity hoisting.
///
/// The list does not hold every scratch function, so false does not mean that
/// `c` can collect. `eco_scratch_finish`, which builds a list, can collect and
/// is not listed. `eco_scratch_abandon` cannot, and is not listed either.
inline bool isScratchHelper(llvm::StringRef c) {
    return c == "eco_scratch_mark" || c == "eco_scratch_push_boxed" ||
           c == "eco_scratch_push_scalar" || c == "eco_string_scratch_mark" ||
           c == "eco_string_scratch_push_cp" || c == "eco_string_scratch_push_unit" ||
           c == "eco_string_leaves_mark" || c == "eco_string_leaves_push" ||
           c == "eco_string_leaf_at" || c == "eco_string_leaves_pop";
}

/// Returns whether `c` is one of the libm functions that count as gc-leaf
/// whatever their declaration says.
///
/// On LLVM IR the backend asks `llvm::callsGCLeafFunction`, which is given the
/// target's library information. `EcoCapHoistPlan` and `EcoGcFreePropagation`,
/// which classify calls in MLIR, cannot, and use this list instead. A library
/// function that is not in it is judged by its declaration.
inline bool isLibmLeaf(llvm::StringRef c) {
    static const char *names[] = {
        "asin", "acos",  "atan",  "atan2", "sin",   "cos",  "tan",
        "exp",  "log",   "log2",  "log10", "pow",   "sqrt", "floor",
        "ceil", "trunc", "round", "fabs",  "fmod",  "ldexp"};
    for (const char *n : names)
        if (c == n)
            return true;
    return false;
}

/// Returns whether `c` is the name of a headroom breaker: a runtime function
/// that never collects but allocates from the nursery, and so uses up headroom
/// that a hoisted capacity check reserved.
///
/// These are `eco_gc_alloc_region_fast` and every name of the form
/// `eco_alloc_*_fast`. They are gc-leaf, so a capacity-hoisting analysis must
/// test for them before it treats a gc-leaf call as harmless.
inline bool isHeadroomBreaker(llvm::StringRef c) {
    return c == "eco_gc_alloc_region_fast" ||
           (c.starts_with("eco_alloc_") && c.ends_with("_fast"));
}

/// Returns how a direct call to `callee` is classified after the expansions
/// that precede capacity hoisting.
///
/// `__eco_list_tail_inline` is `NotLeaf`, because its expansion calls
/// `eco_list_tail_hybrid`, which can collect. The expansion of `__eco_value_eq`
/// calls `Elm_Kernel_Utils_equal`, so it is `Leaf` only when `valueEqLeaf` is
/// true. The caller may pass true only if that function is, or will be made,
/// gc-leaf. Cursor markers and scratch helpers are `Leaf`.
///
/// Every other callee is `FromDecl`, including some whose gc-leaf attribute
/// misleads. `__eco_alloc_inline` and the headroom breakers use nursery room, so
/// a caller must test for them first. `__eco_sat_begin` and `__eco_sat_end` are
/// declared gc-leaf although their expansion makes a closure call.
inline Hoist hoistView(llvm::StringRef callee, bool valueEqLeaf) {
    if (callee == "__eco_list_tail_inline")
        return Hoist::NotLeaf;
    if (callee == "__eco_value_eq")
        return valueEqLeaf ? Hoist::Leaf : Hoist::NotLeaf;
    if (isCursorMarker(callee) || isScratchHelper(callee))
        return Hoist::Leaf;
    return Hoist::FromDecl;
}

/// Whether a call can reach a collection once every expansion before RS4GC has
/// run, as the final view classifies it.
///
/// `Leaf` means that the call cannot, and `Poison` that it is taken to be able
/// to. `FromDecl` means that the callee is not in the table. Unless its name is
/// a marker's (see `isMarkerName`), what decides is whether it is gc-leaf, a
/// libm function or a leaf intrinsic. `UnlessCovered` means leaf only inside a
/// function that capacity hoisting covers, which is one whose callers have
/// already reserved the room it allocates, so that its allocations are
/// unchecked. `ValueEq` means leaf only when `Elm_Kernel_Utils_equal` is planned
/// to be gc-leaf.
enum class Final { FromDecl, Leaf, Poison, UnlessCovered, ValueEq };

/// Returns whether `c` starts with `__eco_`, as the name of every marker does.
///
/// Some functions that are defined, such as `__eco_init_globals`, have the
/// prefix too, so the answer identifies a marker only for a declaration.
/// `EcoGcFreePropagation` reports an error when it meets a call to a declared
/// function with such a name that `finalView` classifies as `FromDecl`, so
/// every marker needs a row in `finalView`.
inline bool isMarkerName(llvm::StringRef c) { return c.starts_with("__eco_"); }

/// Returns how a call to `c` is classified once every expansion before RS4GC
/// has run.
///
/// `__eco_alloc_inline` expands into a nursery allocation whose slow path can
/// collect, unless capacity hoisting has made it unchecked, so it is
/// `UnlessCovered`. `__eco_alloc_inline_dyn`, whose size is known only at run
/// time, has the same slow path and is never covered by hoisting, so it is
/// `Poison`. `__eco_list_tail_inline` is `Poison` too, and so are
/// `__eco_sat_begin` and `__eco_sat_end`, which bracket a closure call.
/// `__eco_value_eq` is `ValueEq`. The other markers in the table, which resolve,
/// cast or read a heap value, are `Leaf`, as are the scratch helpers. Anything
/// else is `FromDecl`.
inline Final finalView(llvm::StringRef c) {
    if (c == "__eco_alloc_inline")
        return Final::UnlessCovered;
    if (c == "__eco_list_tail_inline" || c == "__eco_sat_begin" ||
        c == "__eco_sat_end" || c == "__eco_alloc_inline_dyn")
        return Final::Poison;
    if (c == "__eco_value_eq")
        return Final::ValueEq;
    if (c == "__eco_resolve_fwd" || c == "__eco_reresolve_fwd" || c == "__eco_get_tag_inline" ||
        c == "__eco_list_head_inline" || c == "__eco_string_len_inline" ||
        c == "__eco_string_shape_inline" || c == "__eco_string_data_inline" ||
        c == "__eco_list_node_kind_inline" ||
        c == "__eco_hashed_hash_inline" || c == "__eco_hptr_to_raw" ||
        c == "__eco_slot_to_hptr" || c == "__eco_hptr_to_slot" ||
        isCursorMarker(c) || isScratchHelper(c))
        return Final::Leaf;
    return Final::FromDecl;
}

/// Returns whether a declaration of `c` must be gc-leaf once the markers have
/// been expanded: 1 if it must, 0 if it must not, and -1 if the table says
/// nothing about `c`.
///
/// The table does not list every function that an expansion calls, so -1 does not
/// mean that none calls `c`. The slow paths `eco_list_tail_hybrid`,
/// `eco_alloc_inline_slow` and `eco_ensure_nursery_slow` must not be gc-leaf,
/// because they can collect. `Elm_Kernel_Utils_equal` must be gc-leaf when `veq`
/// is true, which means that the plan counted it as gc-leaf, and must not be
/// when `veq` is false.
inline int expansionCalleeLeaf(llvm::StringRef c, bool veq) {
    if (c == "eco_list_tail_hybrid" || c == "eco_alloc_inline_slow" ||
        c == "eco_ensure_nursery_slow")
        return 0;
    if (c == "eco_list_head_hybrid" || c == "__eco_resolve_fwd" || c == "__eco_reresolve_fwd" ||
        c == "eco_hashed_view_hash" || c == "eco_string_data" || c == "__eco_hptr_to_raw" ||
        c == "eco_follow_forward" || c == "__eco_slot_to_hptr" ||
        c == "eco_bump_state" || isScratchHelper(c))
        return 1;
    if (c == "Elm_Kernel_Utils_equal")
        return veq ? 1 : 0;
    return -1;
}

/// Returns whether `c` is a name whose gc-leaf attribute is accepted without a
/// plan to account for it: that of a runtime function, a kernel function, an
/// LLVM intrinsic, a libm function, or one of `elm_bytebuffer_len` and
/// `elm_bytebuffer_data`, which only read a buffer and never allocate.
///
/// Apart from the libm and `elm_bytebuffer_*` names, the test is by prefix
/// (`eco_`, `__eco_`, `Elm_Kernel_`, `Eco_Kernel_`, `llvm.`), so it accepts any
/// function so named.
inline bool isTrustedLeafDecl(llvm::StringRef c) {
    return c.starts_with("eco_") || c.starts_with("__eco_") ||
           c.starts_with("Elm_Kernel_") || c.starts_with("Eco_Kernel_") ||
           c.starts_with("llvm.") || isLibmLeaf(c) ||
           c == "elm_bytebuffer_len" || c == "elm_bytebuffer_data";
}

} // namespace eco::markers

#endif // ECO_MARKER_FACTS_H
