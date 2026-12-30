// A second stack, for Elm objects whose lifetime ends with a stretch of the function that made them.
//
// The pass from `createEcoStackObjectsPass` finds such objects. Compiled code saves the stack pointer, bumps it for each
// object, and restores it at the end of the stretch. The objects have their usual heap layout, so whatever reads them
// need not know where they are.
//
// The area is one address reservation below `HPOINTER_ADDRESS_LIMIT`, so a word that refers into it is an ordinary
// HPointer. It lies outside the heap range: `Allocator::isInHeap` is false for it, and no collector traces, moves or
// frees an object in it. An external root scanner reports the child slots of its objects to every collection.
//
// The pass keeps two rules, on which this rests:
//
// - No object of the collected heap refers into the area.
// - Every word of an object here is written before the next collection can run. The scanner relies on it (`StackScan`).
//
// The area belongs to the mutator thread, of which there is one (HEAP_007).
#ifndef ECO_OBJECT_STACK_H
#define ECO_OBJECT_STACK_H

#include <cstddef>

/// The state of the stack. Objects lie end to end in `[base, ptr)`. Compiled code reads and writes `ptr` by the symbol
/// `eco_object_stack`, so it must stay the first member. All three are null until `eco_object_stack_init` runs.
struct EcoObjectStack {
    char* ptr;
    char* end;
    char* base;
};
extern "C" EcoObjectStack eco_object_stack;

/// Reserves the area and registers its root scanner, if that has not been done since the heap was last reset. The
/// `main` of a program that has objects on the stack calls it first. Terminates the process if the reservation fails.
extern "C" void eco_object_stack_init();

namespace Elm {

class ObjectStack {
public:
    /// Returns whether `p` is an address in the area.
    static bool contains(const void* p) {
        const char* c = static_cast<const char*>(p);
        return c >= eco_object_stack.base && c < eco_object_stack.end;
    }

    /// While one of these lives, the scanner reports every slot. Otherwise it leaves out what cannot refer to a young
    /// object, which is right for a minor collection but not for a mark.
    class ScanAll {
    public:
        ScanAll() { scan_all_ = true; }
        ~ScanAll() { scan_all_ = false; }
        ScanAll(const ScanAll&) = delete;
        ScanAll& operator=(const ScanAll&) = delete;
    };
    static bool scanningAll() { return scan_all_; }

private:
    static inline bool scan_all_ = false;
};

} // namespace Elm

#endif // ECO_OBJECT_STACK_H
