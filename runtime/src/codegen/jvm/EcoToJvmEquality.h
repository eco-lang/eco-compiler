//===- EcoToJvmEquality.h - typed equality methods for eco.value.eq ---------===//
//
// `==` on two Elm values compares them by structure. On the JVM the general way
// to do that is the Java method `Structural.equal`, which finds out what the two
// objects are as it goes. Where the compiler knows the type of the operands, this
// component generates a method for that type instead, which reads the fields of
// the expected classes directly.
//
// The operation is `eco.value.eq`. It may carry an attribute `type_id`, the index
// in the module's `eco.type_table` of the type that both operands have. The
// compiler records that type only when the setting `valueEqTypes` is on, and may
// write it in another form, as a type descriptor or a type key. The functions of
// EcoTypeKeys.h turn those forms into an index, and the one that the module needs
// must have run first.
//
// Every `eco.value.eq`, with or without a `type_id`, is called a site here.
// `EqPlan` reads the sites and the type table, decides how each site is lowered,
// and generates the methods. They are static methods called `eq$<type id>`, all in
// one class.
//
// `Structural.equal` defines the answer. A generated method must give the same one
// for every pair of values, and is only a faster way to it. It works like this:
//
//   * An object is equal to itself, even if it holds a NaN.
//   * If both objects are instances of the class that the type's layout gives
//     (EcoToJvmShapes.h), the fields are compared. An object of a subclass, such as
//     one with a hash slot, is an instance too. For a constructor the two tags must
//     also be equal and belong to a constructor of the type that has fields. If the
//     tags differ and neither is above the type's largest, the values are unequal.
//   * Any other pair is passed to `Structural.equal`. Examples are a constructor
//     without fields, which is a constant, and an object that a kernel built in
//     another class.
//   * An Int or Char field is compared as a number, and a Float field by IEEE 754,
//     so that NaN is unequal to itself.
//   * An object field is compared according to its type: a String by `Rt.stringEq`,
//     a type that has a method by that method, and most others by
//     `Structural.equal`. A field whose type is a type variable may hold a boxed
//     Float. It is compared by a helper method, `slot$`, because two boxed Floats
//     in a field are compared by IEEE 754 even if they are one object.
//   * A list is compared in a loop over its cells. The loop ends when both lists
//     reach the same object or two heads differ. Otherwise the rest of the
//     comparison is passed to `Structural.equal` at a node that is not a cell of
//     the element's class, and at a chunk view whose run goes on after the view's
//     own element. A chunk view is a node that stands for a run of elements in an
//     array (runtime/jvm/src/eco/runtime/ListChunk.java).
//
// Not every type gets a method. A type that contains itself, directly or through
// other types that would have methods, gets none, so generated methods never call
// each other in a cycle and the depth of their calls does not grow with the data.
// The tail of a list does not count as something the list contains.
//
// There is also no method for:
//
//   * a primitive type, a function type or a type variable;
//   * the empty record, a custom type whose constructors have no fields, and a
//     type with a layout too wide to have a class of its own;
//   * a type that the compiler does not represent with an object of its own for
//     every constructor that has fields. These are the kinds `TKWrapper`,
//     `TKNullable` and `TKTagged` of the type table, which are described in
//     compiler/src/Compiler/GenerateMlir/TypeTable.elm;
//   * a type that the type table marks as one that needs special treatment, such
//     as `Dict`, `Set` and `Array`, except `Maybe`;
//   * a type with a constructor whose name ends in `_elm_builtin`, or whose tag is
//     0xFFF0 or above, a range reserved for values that the kernels know.
//
// The JVM's compiler inlines only methods of limited size. If a type has at least
// two constructors with fields and its method is likely to be too long, the
// comparison of each such constructor's fields moves to a helper method,
// `eq$<type id>$<tag>`.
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

/// How an `eco.value.eq` is lowered.
enum class SiteKind {
    Generic, ///< By a call of `Rt.valueEq`, which calls `Structural.equal`.
    String,  ///< By a call of `Rt.stringEq`.
    Method,  ///< By a call of the type's generated method.
};

/// The decision how each `eco.value.eq` of one module is lowered, together with the methods that this calls for.
///
/// A new plan is empty: every type is lowered as `Generic`. Call `build` once, before any other member is used. Then
/// ask `site` about each operation, and call `emitClass` so that the methods exist in the program. The plan refers to
/// nothing in the module after `build`.
class EqPlan {
public:
    /// Creates an empty plan.
    EqPlan();
    ~EqPlan();
    EqPlan(const EqPlan &) = delete;
    EqPlan &operator=(const EqPlan &) = delete;

    /// Makes the plan for `module`. `package` is put as it stands before the class name `Eq`, so it should end in a
    /// slash. `shape_keys` must be what `shapes::collectLayoutKeys` returns for the module.
    ///
    /// Each `type_id` must already be an index into the type table. Type descriptors and type keys (EcoTypeKeys.h) must
    /// have been replaced before. No error is reported. A type is lowered as `Generic` if the table does not have it,
    /// or does not have all of its fields or constructors.
    void build(mlir::ModuleOp module, const std::string &package, const std::vector<std::string> &shape_keys);

    /// Returns how to lower an `eco.value.eq` whose `type_id` is `id`. An operation without a `type_id` must be
    /// lowered as `Generic`.
    SiteKind site(int64_t id) const;
    /// Returns the internal name of the class that holds the methods. It is empty before `build`. The class exists only
    /// if there is a method to put in it. The reference is valid as long as the plan.
    const std::string &className() const { return cls; }
    /// Returns the name of the method for the type `id`. The method exists only if `site(id)` is `Method`.
    static std::string methodName(int64_t id);
    /// The descriptor of every generated method: it takes two objects and returns whether they are equal.
    static constexpr const char *Desc = "(Ljava/lang/Object;Ljava/lang/Object;)Z";

    /// Generates the class with the methods, or nothing if no type has one. Returns an empty string, or a message that
    /// names the class or method if it fails.
    ///
    /// The methods refer to the classes of the layouts in `shape_keys`, which must be generated too.
    std::string emitClass(ModuleBuilder &builder) const;

    /// Returns a line of statistics: how many `eco.value.eq` the module has, how many of those with a `type_id` are
    /// lowered in each way, how many have no `type_id`, and how many types have a method. It starts with `; `, so that
    /// it can follow other text. It is empty if no `eco.value.eq` has a `type_id`.
    std::string statsText() const;

    /// The plan's data, with the functions that work it out and those that generate the methods. It is defined in the
    /// source file.
    struct Impl;

private:
    std::string cls;
    std::unique_ptr<Impl> impl;
};

} // namespace eco::jvm::equality

#endif // ECO_JVM_ECOTOJVMEQUALITY_H
