//===- BoxPolicy.hpp - The assert that no primitive is ever boxed ----------===//
//
// A program must never make a heap object just to hold one Int, Float or Char. This header holds the check that aborts
// a program that does.
//
// Such an object, an `ElmInt`, `ElmFloat` or `ElmChar`, is called a primitive box. Fields of heap objects and captures
// of closures can hold these three types as raw bits, with a kind that says how to read them. Bool is not covered: it
// is an embedded constant and never a heap object.
//
// The runtime functions that box a raw primitive each run `ECO_ASSERT_NO_PRIMITIVE_BOX`:
//   - `alloc::allocInt`, `alloc::allocFloat` and `alloc::allocChar`;
//   - `eco_alloc_int`, `eco_alloc_float` and `eco_alloc_char`, and the `_fast` and `_slow` forms of each;
//   - `SnapshotStore::box`, for a value of one of the three types.
// Compiled code calls the `eco_alloc_*` functions for every primitive `eco.box`. It never allocates one inline or in
// an allocation group, so its boxes are checked too. A new function that boxes a raw primitive must run the
// check itself. Nothing in the general allocation functions does so.
//
// Two switches relax the check. `ECO_FORBID_PRIMITIVE_BOXES` removes it from a build. `eco_primitive_boxes_permitted`
// turns it off in a running process, for unit tests and hand-written MLIR that box on purpose, for instance to have a
// simple object without children. The eco driver and the programs it builds leave it false.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_ALLOCATOR_BOX_POLICY_HPP
#define ECO_ALLOCATOR_BOX_POLICY_HPP

#include <cstdint>

/// Whether the check is compiled in: 1 for yes, 0 for no.
///
/// It does not depend on `NDEBUG`, so a release build keeps the check. Setting it to 0 is the way out if a program
/// turns out to need a box. Set it for the whole build: the runtime defines the two symbols below only at 1, and a
/// box-making function compiled at 0 is not checked.
#ifndef ECO_FORBID_PRIMITIVE_BOXES
#define ECO_FORBID_PRIMITIVE_BOXES 1
#endif

#if ECO_FORBID_PRIMITIVE_BOXES
extern "C" {
/// Whether this process may make primitive boxes. It starts as false.
///
/// Access to it is not synchronised, so change it only while no other thread can make a box, because
/// making one reads it.
extern bool eco_primitive_boxes_permitted;
/// Reports on stderr that a box of the type `tag` was made, and aborts the process.
///
/// `tag` must be `Tag_Int`, `Tag_Float` or `Tag_Char`; any other value is reported as a Char. The report includes the
/// innermost frames of the current stack, except on Windows.
[[noreturn]] void eco_primitive_box_forbidden(uint32_t tag);
}
/// Aborts through `eco_primitive_box_forbidden(tag)` unless `eco_primitive_boxes_permitted` is set.
///
/// A function that makes a primitive box must run this before it returns the box, and pass the box's heap tag. The box
/// may already be allocated by then. `tag` is evaluated only when the check fails. With
/// `ECO_FORBID_PRIMITIVE_BOXES` at 0 the macro does nothing and generates no code. Use it as a
/// statement, not in an expression.
#define ECO_ASSERT_NO_PRIMITIVE_BOX(tag)                                                       \
    do {                                                                                       \
        if (__builtin_expect(!eco_primitive_boxes_permitted, 0)) eco_primitive_box_forbidden(tag); \
    } while (0)
#else
#define ECO_ASSERT_NO_PRIMITIVE_BOX(tag) ((void)0)
#endif

#endif  // ECO_ALLOCATOR_BOX_POLICY_HPP
