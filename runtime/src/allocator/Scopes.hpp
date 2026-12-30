// Scopes: stretches of a run whose allocations are all dead at their end.
//
// The pass from `createEcoScopesPass` finds calls and loop iterations of which nothing but numbers and embedded constants
// comes out. At the end of such a scope the nursery's bump pointer is set back to where it was at the begin, so the next
// scope uses the same memory. Nothing is set back if
//
// - a minor collection has run in between, or something allocated in the scope may be kept (`breaks` has changed), or
// - an object older than the scope was written in place (`written`), as it may now refer to a newer one.
//
// Scopes nest and end in the reverse order. Compiled code does the begin and the end itself (`expandScopes` in
// EcoBackend.cpp), and calls `eco_scope_end_slow` only if the bump pointer has moved. An empty scope is then only some
// loads and stores.
//
// The state belongs to the mutator thread, of which there is one (HEAP_007).
#ifndef ECO_SCOPES_H
#define ECO_SCOPES_H

#include <cstdint>

/// The state of the innermost open scope. `expandScopes` knows the layout.
struct EcoScopeState {
    char* begin;           ///< The bump pointer at its begin, or null if no scope is open.
    char* written;         ///< The lowest object below `begin` that was written in place since, or the highest address.
    std::uint64_t breaks;  ///< Changes whenever none of the open scopes may be set back any more.
};
extern "C" EcoScopeState eco_scope_state;

/// Ends a scope in which the bump pointer has moved, and sets it back to `begin` if that is allowed. Compiled code has
/// restored the state of the enclosing scope already. `breaks` is the number at the begin, `written` what
/// `EcoScopeState::written` was at the end, and `stack` the object stack's pointer at the begin. Never collects.
extern "C" void eco_scope_end_slow(char* begin, std::uint64_t breaks, char* written, char* stack);

/// Says that what is allocated from now on may outlive the open scopes. The thunk of each top-level constant calls it
/// first, as its value is kept.
extern "C" void eco_scope_constant();

namespace Elm::scopes {

/// The number of minor collections so far. It also changes when a nursery is set up.
inline std::uint64_t minor_epoch = 1;

/// To be called at the start of each minor collection and when a nursery is set up.
inline void noteNurseryMoved() {
    ++minor_epoch;
    ++eco_scope_state.breaks;
}

/// To be called when something allocated now is stored outside the heap and stays there.
inline void noteKept() {
    if (eco_scope_state.begin != nullptr) ++eco_scope_state.breaks;
}

/// To be called before the object at `p` is written in place.
inline void noteWrite(void* p) {
    char* const c = static_cast<char*>(p);
    if (__builtin_expect(c < eco_scope_state.begin, 0) && c < eco_scope_state.written) eco_scope_state.written = c;
}

/// To be called when an object is allocated outside the nursery that will refer to objects in it.
inline void noteOutsideObject() { eco_scope_state.written = nullptr; }

inline bool anyOpen() { return eco_scope_state.begin != nullptr; }

} // namespace Elm::scopes

#endif // ECO_SCOPES_H
