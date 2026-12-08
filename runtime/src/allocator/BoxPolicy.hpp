//===- BoxPolicy.hpp - The assert that no primitive is ever boxed ----------===//
//
// REP_BOX_002 (plans/primitive-boxing-zero.md §7): a program never makes a box of an Int, Float or Char (an
// `ElmInt`, `ElmFloat` or `ElmChar` heap object). With ECO_FORBID_PRIMITIVE_BOXES at 1, every place that makes one
// first runs ECO_ASSERT_NO_PRIMITIVE_BOX, which aborts the program with a FATAL naming the type and the stack. At 0
// the check is compiled out entirely: no load, no branch, no code. The define is independent of NDEBUG, so a release
// build keeps the check; it is the escape hatch for a case that turns out to need a box (D1, D3).
//
// The places are the runtime's boxing helpers: `alloc::allocInt`/`allocFloat`/`allocChar` (HeapHelpers.hpp),
// `eco_alloc_int`/`float`/`char` and their `_fast` and `_slow` forms (RuntimeExports.cpp), and the snapshot store's
// box (SnapshotStore.cpp). Compiled code reaches the same helpers: a primitive `eco.box` is never allocated inline or
// in an allocation group (§5).
//
// Unit tests create boxes on purpose (a GC test uses an `ElmInt` as a convenient leaf), and link the same runtime,
// so a test binary sets `eco_primitive_boxes_permitted` before its unit suites run. A program never sets it.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_ALLOCATOR_BOX_POLICY_HPP
#define ECO_ALLOCATOR_BOX_POLICY_HPP

#include <cstdint>

// On since 2026-12-08, when every workload boxed nothing (plans/primitive-boxing-zero.md §8). Set 0 to compile the
// check out, for a case that turns out to need a box.
#ifndef ECO_FORBID_PRIMITIVE_BOXES
#define ECO_FORBID_PRIMITIVE_BOXES 1
#endif

#if ECO_FORBID_PRIMITIVE_BOXES
extern "C" {
// Whether boxes may be made: false in a program; a unit-test binary sets it for its unit suites.
extern bool eco_primitive_boxes_permitted;
// Prints a FATAL naming the box's type (`tag`, Tag_Int, Tag_Float or Tag_Char) and the current stack, and aborts.
[[noreturn]] void eco_primitive_box_forbidden(uint32_t tag);
}
#define ECO_ASSERT_NO_PRIMITIVE_BOX(tag)                                                       \
    do {                                                                                       \
        if (__builtin_expect(!eco_primitive_boxes_permitted, 0)) eco_primitive_box_forbidden(tag); \
    } while (0)
#else
#define ECO_ASSERT_NO_PRIMITIVE_BOX(tag) ((void)0)
#endif

#endif  // ECO_ALLOCATOR_BOX_POLICY_HPP
