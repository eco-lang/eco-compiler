//===- EcoToJvmEquality.h - typed equality methods for eco.value.eq ---------===//
//
// JVM phase 5 H14 stage 2 (plans/jvm-phase5-09-equality.md). Under the compiler switch
// `valueEqTypes` every eco.value.eq carries `type_id`, a type-table id of the type both operands
// have (design_docs/jvm-backend/profile.md §4d). For such a site the lowering calls
//
//   * Rt.stringEq for a String;
//   * a generated static method <pkg>Eq.eq$<id>(Object,Object)Z for a type it can specialise;
//   * Rt.valueEq (Structural.equal) for everything else, and for a site without type_id.
//
// The methods are exactly Structural.equal (the semantic specification), only faster:
//
//   * the same object is equal (a NaN-holding one too);
//   * every fast path is guarded by `instanceof` of the class the type's layout names (a
//     hash-slotted <Layout>$H subclass passes), and for constructors by equal tags within the
//     type's own tags; any other pair (a constant, a kernel value of a type with a fake
//     constructor, a Json Value, a generic or unexpected class) goes to Structural.equal;
//   * typed slots (J/D/C) compare raw, Floats by IEEE ==, as Structural compares a pair of typed
//     slots; a boxed slot compares by its static type: a String by Rt.stringEq, a type with a
//     method by that method, any other type by Structural.equal (identity first, as Structural's
//     nested pairs), and a type variable or unknown id by the class's slot$ helper (a Double pair
//     by IEEE == even when it is one object, as Structural's `leaf`);
//   * a list loops over its cells (no recursion over the spine); the tail of a cell pair that is
//     not of the element's cell class goes to Structural.equal;
//   * a type that can reach itself (Expr, Can.Type, a list of a tree...) gets no method: its sites
//     and its fields use Structural.equal, so no generated method recurses with the data; the
//     methods' call graph is a DAG bounded by the static type;
//   * no method for: type variables, functions, Bool, Unit, wide layouts (over 125 slots), empty
//     records, Wrapper/Nullable/Tagged kinds, elm/core's Dict, Set and Array (type_meta builtin,
//     or a *_elm_builtin constructor), and any type with a reserved constructor tag (0xFFF0 and
//     above: Json, SeqDict, Dict nodes).
//
// A constructor type whose inline body would pass about 250 bytecode bytes has one helper
// eq$<id>$<tag> per constructor with fields, so every hot method stays under HotSpot's 325-byte
// inlining limit.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JVM_ECOTOJVMEQUALITY_H
#define ECO_JVM_ECOTOJVMEQUALITY_H

#include "JvmSsaBuilder.h"

#include "mlir/IR/BuiltinOps.h"

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace eco::jvm::equality {

// How an eco.value.eq is lowered.
enum class SiteKind {
    Generic, // Rt.valueEq
    String,  // Rt.stringEq
    Method,  // <pkg>Eq.eq$<id>
};

class EqPlan {
public:
    EqPlan();
    ~EqPlan();
    EqPlan(const EqPlan &) = delete;
    EqPlan &operator=(const EqPlan &) = delete;

    // Reads the module's eco.type_table and every eco.value.eq's type_id; `shape_keys` are the
    // module's generated layout keys (shapes::collectLayoutKeys). Never fails: whatever it does not
    // understand is lowered generically.
    void build(mlir::ModuleOp module, const std::string &package, const std::vector<std::string> &shape_keys);

    // The lowering of an eco.value.eq with `type_id` = id.
    SiteKind site(int64_t id) const;
    // The class holding the methods.
    const std::string &className() const { return cls; }
    // "eq$<id>".
    static std::string methodName(int64_t id);
    static constexpr const char *Desc = "(Ljava/lang/Object;Ljava/lang/Object;)Z";

    // Emits the class (nothing when no method is needed). Returns "" or an error.
    std::string emitClass(ModuleBuilder &builder) const;

    // "eq: <n> sites typed (<m> methods, <s> String, <g> generic)" for --method-stats.
    std::string statsText() const;

    struct Impl;

private:
    std::string cls;
    std::unique_ptr<Impl> impl;
};

} // namespace eco::jvm::equality

#endif // ECO_JVM_ECOTOJVMEQUALITY_H
