//===- Registry.hpp - Eco-thread table of entries that hold heap references -------===//
//
// C++ state that must keep Elm heap values across calls cannot hold them as raw pointers, because the
// collector moves objects and frees what it cannot reach. A `Registry` is a table that gives such
// state a home: each entry is stored under an `int64_t` id, its heap references are kept as encoded
// HPointer words, and the registry reports those words to the collector, which keeps the values alive
// and updates each word in place when it moves the value.
//
// The reporting is done by an external root scanner, as `RootSet::addExternalRootScanner` describes.
// A heap reset destroys the root sets and their scanners, while a registry, which must live for the
// whole process, survives it. Every public member function except the constructor therefore first
// compares `Allocator::heapGeneration()` with the generation it last saw. On the first call, and
// whenever the generation has changed, it discards every entry, since their words refer to a heap that
// no longer exists, and registers its scanner with the calling thread's root set. The discarding thus
// happens at the first use after the reset, not during it. A registry whose entries own something
// outside the heap (a watch, a listener) is given a discard hook, called for each entry before it is
// discarded.
//
// `Allocator::cleanupThread` destroys a heap without changing the generation, so a registry that has
// registered its scanner there does not notice it. The entries stay, and neither they nor any added
// afterwards are scanned on a new heap. This lasts until the first use after the generation next changes,
// which discards them all and registers the scanner again.
//
// The scanner keeps a pointer to the registry, so a registry must never be destroyed: create it with
// `new` and never delete it, as in the usage below. Copying is refused.
//
// There is no mutex. Every use, reads included, belongs on the eco thread, the thread that runs the Elm
// scheduler. The scanner is in that thread's root set, and is called when that thread's heap is collected.
//
// Usage:
//     struct Watch { uint64_t routerEnc = 0, taggerEnc = 0;
//         template <typename F> void forEachWord(F&& f) { f(routerEnc); f(taggerEnc); } };
//     static Registry<Watch>& watches() {
//         static auto* r = new Registry<Watch>("eco-system-watches");  // never deleted
//         return *r;
//     }
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_CORE_REGISTRY_HPP
#define ECO_SYSTEM_CORE_REGISTRY_HPP

#include "eco-system/Core/Core.hpp"
#include "allocator/RootSet.hpp"

#include <cstdint>
#include <unordered_map>
#include <utility>

namespace Eco::System {

/// A table of `Entry` values keyed by `int64_t` id, whose heap references the collector keeps alive
/// and updates, and which empties itself on its first use after a heap reset.
///
/// `Entry` must be movable and provide
///     template <typename F> void forEachWord(F&& f);
/// which calls `f(uint64_t&)` on every encoded HPointer word the entry holds, and on nothing else: the
/// raw bits of an Int, Float or Char must not be reported. The words a call reports are the ones the
/// collector keeps alive, so an entry must report every HPointer word it stores, however many it holds
/// at the time; a word that is zero is skipped. Nothing checks this. `forEachWord` runs during a
/// collection, so it must not allocate on the Elm heap or use this registry, and it must pass the stored
/// word itself, not a copy, because `f` may rewrite it.
///
/// The thread must have a heap when a call registers the scanner, which is the first call to a member
/// function other than the constructor, and the first after each heap reset. Nothing checks this.
///
/// Ids are handed out in increasing order from 1 and are never reused by the same registry, including
/// across heap resets, which discard entries but not the id counter.
template <typename Entry>
class Registry {
public:
    /// A function that releases what an entry owns outside the heap. It is given each entry that is being
    /// discarded because of a heap reset, during the first call to a member function after the reset; if
    /// no such call is made, it does not run. `erase` does not call it.
    ///
    /// It must not allocate on the heap, or read the entry's words, which refer to the heap that was
    /// reset. It must not add or remove entries of the registry, which is iterating over them, and must
    /// not throw.
    using DiscardHook = void (*)(Entry&);

    /// Creates an empty registry whose scanner is labelled `scannerName` in the collector's statistics.
    /// The pointer is kept, so `scannerName` must have static lifetime, such as a string literal; a null
    /// one is replaced by a generated label, as `RootSet::addExternalRootScanner` describes. The scanner is
    /// registered on the first call to any other member function, not here. `onDiscard` may be null, for
    /// entries that own nothing outside the heap.
    explicit Registry(const char* scannerName, DiscardHook onDiscard = nullptr)
        : name_(scannerName), onDiscard_(onDiscard) {}

    Registry(const Registry&) = delete;
    Registry& operator=(const Registry&) = delete;

    /// Returns the table itself, for iteration or direct changes. Words stored in it are scanned like
    /// those added through `insert`.
    ///
    /// The reference stays valid for the registry's lifetime, but a later call to any member function
    /// empties the table if the heap has been reset in between. As with any `std::unordered_map`, adding an
    /// entry may invalidate iterators, and erasing one invalidates those to it.
    ///
    /// Ids placed in the table directly do not advance the id counter, so `insert` may later reach one of
    /// them, with the result its comment describes.
    std::unordered_map<int64_t, Entry>& map() {
        ensure();
        return m_;
    }

    /// Stores `e` under the next id and returns the id. If an entry was placed under that id through `map`
    /// and is still there, that entry stays, `e` is discarded, and the id is returned all the same.
    int64_t insert(Entry e) {
        ensure();
        int64_t id = nextId_++;
        m_.emplace(id, std::move(e));
        return id;
    }

    /// Returns the entry stored under `id`, or null if there is none.
    ///
    /// The pointer is invalidated when the entry is erased, and when the next call after a heap reset
    /// empties the table. Code that erases from this registry, resets the heap or calls back into Elm in
    /// between may cause either, so look the entry up again by id afterwards. Adding entries leaves the
    /// pointer valid. A collection updates the words in the entry, so a copy of one taken before an
    /// allocation may be stale after it.
    Entry* find(int64_t id) {
        ensure();
        auto it = m_.find(id);
        return it == m_.end() ? nullptr : &it->second;
    }

    /// Removes the entry stored under `id`, and returns whether there was one. The discard hook is not
    /// called for it.
    bool erase(int64_t id) {
        ensure();
        return m_.erase(id) != 0;
    }

    /// Returns the number of entries in the table.
    size_t size() {
        ensure();
        return m_.size();
    }

private:
    /// Empties the table, giving each entry to the discard hook first, and registers the scanner, on the
    /// first call and whenever the heap generation has changed since the last one; does nothing otherwise.
    /// The generation is recorded before the hook runs, so a hook that calls a member does not start this again.
    void ensure() {
        uint64_t g = Allocator::instance().heapGeneration();
        if (!reg_ || gen_ != g) {
            reg_ = true;
            gen_ = g;
            if (onDiscard_) {
                for (auto& kv : m_) onDiscard_(kv.second);
            }
            m_.clear();
            Registry* self = this;   // the registry is never destroyed, so it outlives every scanner
            Allocator::instance().getRootSet().addExternalRootScanner(
                [self](RootSet::EvacuateFn evac) {
                    for (auto& kv : self->m_) {
                        kv.second.forEachWord([&evac](uint64_t& w) {
                            if (w) evac(w);
                        });
                    }
                },
                name_);
        }
    }

    std::unordered_map<int64_t, Entry> m_;
    const char* name_;  ///< The label given for the scanner; may be null. Static lifetime, not owned.
    DiscardHook onDiscard_;  ///< May be null.
    int64_t nextId_ = 1;
    uint64_t gen_ = 0;  ///< The heap generation the scanner was last registered for.
    bool reg_ = false;  ///< Whether the scanner has been registered at all; `gen_` is meaningful only once it has.
};

} // namespace Eco::System

#endif // ECO_SYSTEM_CORE_REGISTRY_HPP
