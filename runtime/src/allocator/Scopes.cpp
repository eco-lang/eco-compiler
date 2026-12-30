// See Scopes.hpp.
#include "Scopes.hpp"

#include "Allocator.hpp"
#include "AllocatorCommon.hpp"
#include "HeapChildWalk.hpp"
#include "ObjectStack.hpp"
#include "ThreadLocalHeap.hpp"

using namespace Elm;

extern "C" EcoScopeState eco_scope_state = {nullptr, reinterpret_cast<char*>(~std::uintptr_t{0}), 0};

namespace {

/// Clears the references into `[lo, hi)`, which is about to be freed, that the objects on the object stack from `from` on
/// hold. Some of those objects may be dead and still be there at the next collection, which scans them.
void clearStackReferences(char* from, const char* lo, const char* hi) {
    for (char* p = from; p < eco_object_stack.ptr; p += getObjectSize(p)) {
        visitHeapChildren(p, [&](HPointer& hp) {
            if (hp.ptr_ind != 0) return;
            const char* const child = static_cast<const char*>(hpToAddr(hp));
            if (child >= lo && child < hi) hp = hpFromBits(nullConsWordFor(0));   // Any embedded constant will do.
        });
    }
}

} // namespace

extern "C" void eco_scope_end_slow(char* begin, std::uint64_t breaks, char* written, char* stack) {
    // An object below `begin` that was written may be dead, but an object that is not may still hold it, and then a
    // collection scans it.
    if (breaks != eco_scope_state.breaks || written < begin) return;
    NurserySpace::NurseryBump& bump = *Allocator::instance().getCurrentThreadHeap()->getNursery().bumpState();
    // The scope may have begun before the object stack was set up.
    char* const from = stack != nullptr ? stack : eco_object_stack.base;
    if (from < eco_object_stack.ptr) clearStackReferences(from, begin, bump.ptr);
    // A collection that was asked for (`NurserySpace::requestMinor`) stays due.
    if (__builtin_expect(bump.end <= bump.ptr, 0)) bump.end = begin;
    bump.ptr = begin;
}

extern "C" void eco_scope_constant() { scopes::noteKept(); }
