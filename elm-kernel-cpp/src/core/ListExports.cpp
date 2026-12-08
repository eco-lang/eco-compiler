// The `extern "C"` exports of elm/core's `List` kernel, declared in `KernelExports.h`, and the helpers
// they share.
//
// Most of the file serves one concern: calling an Elm closure on list elements without breaking either
// the GC or the elements' representation. A list element is stored boxed, as an HPointer, or unboxed, as
// a raw Int, Float or Char, and the slot kind (0 boxed, 1 Int, 2 Float, 3 Char) recorded in its spine node
// says which. A spine node is a cons cell or a chunk view, as `alloc::ListCursor` in
// `allocator/HeapHelpers.hpp` describes; such a mixed spine is called hybrid here. Three facts follow.
//
// - Every closure call and every boxing allocation is a GC point that may move any heap object. So the
//   walks here copy what they need out of the spine with no allocation first, and keep every HPointer
//   they hold across a GC point in a stack root range, re-pushed whenever the vector holding them may
//   have reallocated.
// - A closure may expect an argument boxed or unboxed, and publishes which, with its result's kind, in
//   its header. `kernelListMapN` boxes an unboxed element only when the closure expects that argument
//   boxed, so `List.map2` to `map5` box no element that the closure takes unboxed. The kind an element
//   is passed in is its delivery kind. The unsuffixed exports keep each result in the kind the closure
//   returns; the `_Int`, `_Float` and `_Char` exports, which the compiler selects by the element type of
//   the list a call returns, ask the closure for that kind instead (a boxed result is unboxed), because
//   code compiled for a `List Int` reads each head as a raw Int (HEAP_046). A polymorphic-result kernel
//   closure such as `Debug.log "x"` returns its result boxed, so only those variants give a `List Int`
//   built with it the layout its readers expect.
// - Sorting only permutes, so a sorted list keeps its input's slot kinds. `sortBy` and `sortWith` copy the
//   input into a `RootedElems`, each element in its own kind, pass each element to the closure in the kind
//   the closure's slot takes (boxing it only when that slot is boxed, the callee's ABI), and rebuild the
//   result from the same elements in `listFromPermutation`. No element is boxed to carry it through the
//   kernel (REP_BOX_001).
//
// `List.fromArray` and `List.toArray` return a list they are given unchanged, so a list that Elm code
// wraps in either conversion passes through.

#include "../KernelExports.h"
#include "../DirectCall.hpp"
#include "../ExportHelpers.hpp"
#include "List.hpp"
#include "Utils.hpp"
#include "allocator/Heap.hpp"
#include "allocator/HeapHelpers.hpp"
#include "allocator/ListOps.hpp"
#include "allocator/RuntimeExports.h"
#include <vector>
#include <algorithm>
#include <numeric>
#include <cassert>

using namespace Elm;
using namespace Elm::Kernel;

namespace {

/// A copy of one list element, taken from its spine node.
///
/// An unboxed `head` stays correct after a GC; a boxed one is an unrooted HPointer and may be stale after
/// the next allocation. `tail` is meaningful only when the element came from a cons cell.
struct ConsBits {
    Unboxable head;
    HPointer  tail;
    uint8_t   kind;  ///< The element's slot kind: 0 boxed, 1 Int, 2 Float, 3 Char.
};

// A position in a hybrid spine for `kernelListMapN`, kept as a spine-node HPointer and an index into that
// node's run (always 0 for a cons cell). The two functions below allocate nothing and resolve the node
// afresh on each call, so a position whose node HPointer is rooted stays valid across a GC.

/// Copies the element at the position (`node`, `idx`) into `out`, and returns whether there is one.
///
/// A position past the end of a chunk view's run is first moved to the start of the next node, so `node`
/// and `idx` may change. Returns false, leaving `out` unchanged, at Nil, at any other constant, and at a
/// node that is neither a cons cell nor a chunk view. For a chunk view `out.tail` is set to Nil. Does not
/// allocate.
inline bool listCurrentAt(HPointer& node, uint32_t& idx, ConsBits& out) {
    while (true) {
        if (alloc::isNil(node) || node.ptr_ind != 0) return false;
        void* obj = Allocator::resolveFast(node);
        Header* hdr = static_cast<Header*>(obj);
        if (hdr->tag == Tag_Cons) {
            Cons* c = static_cast<Cons*>(obj);
            out.head = c->head;
            out.tail = c->tail;
            out.kind = static_cast<uint8_t>(
                Elm::tupleFieldKind(hdr->unboxed, 0));
            return true;
        }
        if (hdr->tag == Tag_ConsChunk) {
            ConsChunk* cv = static_cast<ConsChunk*>(obj);
            ListBacking* lb = static_cast<ListBacking*>(
                Allocator::resolveFast(cv->backing));
            uint32_t run = lb->header.size - cv->offset;
            if (cv->len < run) run = cv->len;
            if (idx >= run) {
                node = cv->next;
                idx = 0;
                continue;
            }
            out.head = lb->elems[cv->offset + idx];
            out.tail = alloc::listNil();  // unused by the driver
            out.kind = static_cast<uint8_t>(hdr->unboxed & 0x3);
            return true;
        }
        return false;
    }
}

/// Moves the position (`node`, `idx`) past its element: for a cons cell to its tail, for a chunk view to
/// the next index, which `listCurrentAt` carries on into the next node when the run is exhausted. A node
/// that is neither ends the list by setting `node` to Nil. Does not allocate.
inline void listStepAt(HPointer& node, uint32_t& idx) {
    if (alloc::isNil(node) || node.ptr_ind != 0) return;
    void* obj = Elm::Allocator::resolveFast(node);
    Header* hdr = static_cast<Header*>(obj);
    if (hdr->tag == Tag_Cons) {
        node = static_cast<Cons*>(obj)->tail;
        idx = 0;
    } else if (hdr->tag == Tag_ConsChunk) {
        ++idx;
    } else {
        node = alloc::listNil();
    }
}

//===----------------------------------------------------------------------===//
// Calling a mapper closure with unboxed arguments.
//
// A closure's header records the kind of each argument it takes and of the result it returns. The
// helpers below let `kernelListMapN` describe the kinds it passes in an `EvalParamLayout` and call through
// `eco_apply_closure_eval`, which applies the arguments across a curried closure's stages and writes the
// result into a slot of the closure's result kind.
//===----------------------------------------------------------------------===//

/// A copy of the parts of a closure's header that describe how it is called.
///
/// A copy is used because the closure object may move at any GC point while these values stay the same.
struct ClosureMeta {
    Elm::ClosureKinds ks;  ///< The kind of every value slot, captured values first.
    uint8_t  result_kind;  ///< The kind the closure's evaluator returns its result in.
    uint32_t max_values;   ///< The stage arity: the arguments the evaluator takes, applied ones included.
    uint32_t n_values;     ///< The arguments already applied.
};

/// Returns the call metadata of the closure `closureHP` refers to, which must be a heap closure. Does not
/// allocate.
inline ClosureMeta readClosureMeta(HPointer closureHP) {
    auto* cl = static_cast<Closure*>(
        Elm::Allocator::resolveFast(closureHP));
    ClosureMeta m;
    Elm::snapshotClosureKinds(cl, m.ks);
    m.result_kind = static_cast<uint8_t>(cl->result_kind);
    m.max_values  = static_cast<uint32_t>(cl->max_values);
    m.n_values    = static_cast<uint32_t>(cl->n_values);
    return m;
}

/// Returns the kind the closure described by `meta` expects for its `i`-th argument, counting from the
/// first one not yet captured.
inline uint8_t closureNewArgKind(const ClosureMeta& meta, uint32_t i) {
    return static_cast<uint8_t>(Elm::closureKindAt(meta.ks, meta.n_values + i));
}

/// Appends to `out` the closure result that `eco_apply_closure_eval` wrote to `result_storage` for
/// `result_kind`: an HPointer for 0, the raw Int, Float or Char for 1 to 3.
inline void appendClosureResult(std::vector<Unboxable>& out,
                                const void* result_storage,
                                uint8_t result_kind) {
    Unboxable v;
    switch (result_kind) {
        case 0: {
            HPtr hp;
            std::memcpy(&hp, result_storage, sizeof(HPtr));
            v.p = Elm::Kernel::Export::decode(hp.toBits());
            break;
        }
        case 1: std::memcpy(&v.i, result_storage, sizeof(int64_t)); break;
        case 2: std::memcpy(&v.f, result_storage, sizeof(double));  break;
        default: {
            // Char: the eval result slot holds a 32-bit code point.
            uint32_t c;
            std::memcpy(&c, result_storage, sizeof(uint32_t));
            v = alloc::unboxedChar(c);
            break;
        }
    }
    out.push_back(v);
}

/// Returns the list of the values in `vec`, first to last, as cons cells that all have slot kind
/// `result_kind` (low 2 bits). A GC point.
///
/// When `result_kind` is 0 the values are HPointers, and the caller must root `vec` across the call: each
/// cons may move them.
inline HPointer unboxableVectorToList(const std::vector<Unboxable>& vec,
                                       uint8_t result_kind) {
    HPointer result = alloc::listNil();
    for (auto it = vec.rbegin(); it != vec.rend(); ++it) {
        result = alloc::cons(*it, result, static_cast<u8>(result_kind & 0x3));
    }
    return result;
}

/// The `wantedKind` of `kernelListMapN` that keeps the kind the closure returns its result in.
constexpr int kKeepResultKind = -1;

/// Returns the list of `closureHP` applied to the elements of the `n_args` lists in `lists` taken in step,
/// first to last, as long as the shortest of them. A GC point; the closure is called once per result, in
/// order.
///
/// `n_args` must be 2 to 5, which is asserted. An unboxed element is boxed only when the closure expects
/// that argument boxed, and is otherwise passed in its own kind. The result's cells all have slot kind
/// `wantedKind` (0 to 3), each closure result being asked for in it, or, for `kKeepResultKind`, the kind
/// the closure returns, read once from its header.
///
/// The DirectCall fast path of `kernelListMapN` (DirectCall.hpp): the closure, saturated by `n_args`
/// arguments, is called through one `DirectCall` for every position. Returns false, having done
/// nothing, when the closure does not fit it or its result cannot be stored in `resultKind` without
/// boxing (a raw result for a boxed list); `kernelListMapN` then takes its general path.
///
/// Each element is passed in the kind the closure takes: raw from a cell of that kind, unboxed from a
/// boxed cell, or boxed from a raw cell when the closure takes it boxed. Those boxings are done first,
/// into the rooted `prebox`, and only then, after an allocation, are the elements read again, so that
/// no allocation falls between reading them and the call. `lists`, `closureHP` and `prebox` are rooted
/// before the `DirectCall` and popped after it. The results go into `results`, grown by doubling and,
/// for a boxed result kind, Nil-filled past `count` and rooted whole above the `DirectCall`, its range
/// pushed again (from `afterCall`) whenever it grows.
static bool listMapNDirect(int n_args, HPointer* lists, HPointer& closureHP, uint8_t resultKind,
                           HPointer& out) {
    constexpr int kMaxArgs = 5;
    auto& rs = Allocator::instance().getRootSet();

    size_t saved = rs.stackRangePoint();
    rs.pushStackRootRange(lists, n_args, /*hpointer_mask=*/~uint64_t(0));
    rs.pushStackRootRange(&closureHP, 1, 1);
    HPointer prebox[kMaxArgs];
    for (int i = 0; i < kMaxArgs; ++i) prebox[i] = alloc::listNil();
    rs.pushStackRootRange(prebox, kMaxArgs, /*hpointer_mask=*/~uint64_t(0));
    std::vector<Unboxable> results;
    size_t count = 0;
    Unboxable nilSlot;
    nilSlot.p = alloc::listNil();

    bool fits = false;
    {
        Elm::DirectCall dc(&closureHP, static_cast<uint32_t>(n_args));
        const uint32_t rc = dc.ok() ? dc.resultKind() : 0;
        fits = dc.ok() && (rc == resultKind || (rc == 0 && resultKind != 0));
        const size_t afterCall = rs.stackRangePoint();
        uint32_t idxs[kMaxArgs] = {0};
        ConsBits cb[kMaxArgs];
        auto readAll = [&]() -> bool {
            for (int i = 0; i < n_args; ++i)
                if (!listCurrentAt(lists[i], idxs[i], cb[i])) return false;
            return true;
        };
        while (fits && readAll()) {
            bool boxed = false;
            for (int i = 0; i < n_args; ++i) {
                if (cb[i].kind != 0 && dc.argKind(static_cast<uint32_t>(i)) == 0) {
                    // The closure's slot is boxed: a box its ABI demands (REP_BOX_001), not one made to carry
                    // the element through this kernel.
                    // REP_BOX_002 (plans/primitive-boxing-zero.md §6): a kind-0 callback slot given a raw element. No
                    // program reaches this now (the corpus and self-build censuses count 0); with
                    // ECO_FORBID_PRIMITIVE_BOXES at 1 a box made here aborts.
                    prebox[i] = alloc::boxElement(cb[i].head, cb[i].kind);
                    boxed = true;
                }
            }
            if (boxed) readAll();   // current again after the boxings
            uint64_t args[kMaxArgs];
            for (int i = 0; i < n_args; ++i) {
                const uint32_t ak = dc.argKind(static_cast<uint32_t>(i));
                if (ak == 0) {
                    args[i] = Export::encode(cb[i].kind == 0 ? cb[i].head.p : prebox[i]);
                } else if (cb[i].kind == 0) {
                    canonicalKindDefect("a primitive list head stored boxed", "kernelListMapN");
                } else {
                    args[i] = (ak == 3) ? cb[i].head.c : static_cast<uint64_t>(cb[i].head.i);
                }
            }
            uint64_t r = dc.call(args);
            // A closure has the kinds of its Elm type (REP_CLOSURE_003): a boxed result where the list
            // holds a primitive is a defect, not converted.
            if (rc == 0 && resultKind != 0) canonicalKindDefect("a closure returned an Int, Float or Char boxed", "kernelListMapN");
            Unboxable v;
            switch (resultKind) {
                case 0: v.p = Export::decode(r); break;
                case 3: v = alloc::unboxedChar(static_cast<uint32_t>(r)); break;
                default: v.i = static_cast<int64_t>(r); break;
            }
            if (count == results.size()) {
                results.resize(count < 16 ? 16 : 2 * count, nilSlot);
                if (resultKind == 0) {
                    rs.restoreStackRangePoint(afterCall);
                    rs.pushStackRootRange(reinterpret_cast<HPointer*>(results.data()), results.size(),
                                          /*hpointer_mask=*/~uint64_t(0));
                }
            }
            results[count++] = v;
            for (int i = 0; i < n_args; ++i) {
                if (boxed) prebox[i] = alloc::listNil();
                listStepAt(lists[i], idxs[i]);
            }
        }
        // Shrinking keeps the buffer where it is, so its range stays valid for the build below.
        results.resize(count);
        if (fits) out = unboxableVectorToList(results, resultKind);
        rs.restoreStackRangePoint(afterCall);
    }
    rs.restoreStackRangePoint(saved);
    return fits;
}

/// `lists` and `closureHP` are rooted for the call and written to: each `lists[i]` is advanced along its
/// list, and both are updated by any GC.
HPointer kernelListMapN(int n_args, HPointer* lists, HPointer& closureHP, int wantedKind) {
    // The most input lists any `List.mapN` export passes.
    constexpr int kMaxArgs = 5;
    assert(n_args >= 2 && n_args <= kMaxArgs && "kernelListMapN: n_args must be 2 to 5");

    auto& allocator = Allocator::instance();
    auto& rs = allocator.getRootSet();

    // Read once: the closure may move at a GC point, but the kinds in its header do not change.
    ClosureMeta meta = readClosureMeta(closureHP);
    uint8_t closureSlotKinds[kMaxArgs] = {0};
    for (int i = 0; i < n_args; ++i) {
        closureSlotKinds[i] = closureNewArgKind(meta, static_cast<uint32_t>(i));
    }
    assert(wantedKind >= kKeepResultKind && wantedKind <= 3 && "kernelListMapN: bad wantedKind");
    // An under-saturated call (a merged multi-parameter lambda, such as `\a b -> \c -> ...`, applied to
    // `n_args` of its arguments) returns a partial application, a function value, which is boxed whatever
    // kind the closure returns once saturated.
    const bool saturates = meta.n_values + static_cast<uint32_t>(n_args) >= meta.max_values;
    const uint8_t resultKind =
        wantedKind == kKeepResultKind ? (saturates ? meta.result_kind : uint8_t{0})
                                      : static_cast<uint8_t>(wantedKind);

    if (saturates) {
        HPointer direct;
        if (listMapNDirect(n_args, lists, closureHP, resultKind, direct)) return direct;
    }

    std::vector<Unboxable> results;

    size_t outerSaved = rs.stackRangePoint();
    rs.pushStackRootRange(lists, n_args, /*hpointer_mask=*/~uint64_t(0));
    rs.pushStackRootRange(&closureHP, 1, 1);

    union ResultSlot {
        int64_t  i;
        double   f;
        uint32_t c;   // Char code point (32-bit eval result slot)
        HPtr     p;
        uint64_t bits;
    } resultSlot{};

    // The run index of each list's position; the node half is `lists[i]`, which is rooted.
    uint32_t idxs[kMaxArgs] = {0};
    ConsBits cb[kMaxArgs];

    auto readAll = [&]() -> bool {
        for (int i = 0; i < n_args; ++i) {
            if (!listCurrentAt(lists[i], idxs[i], cb[i])) return false;
        }
        return true;
    };

    while (readAll()) {

        // Box the unboxed elements the closure wants boxed: boxes the closure's ABI demands
        // (REP_BOX_001), the only ones this kernel makes. Before each boxing the root ranges are
        // pushed again so that they cover the elements boxed so far and, for a boxed result
        // kind, the results so far.
        //
        // Boxed elements are not taken from `cb` here: a boxing at a lower index could move a higher
        // index's element and leave its copy in `cb` stale, and rooting a stale value would corrupt the
        // root scan. Their `prebox` slots stay null until all the boxing is done.
        HPointer prebox[kMaxArgs] = {};
        uint8_t  deliveryKinds[kMaxArgs] = {0};
        for (int i = 0; i < n_args; ++i) {
            uint8_t closureKind = closureSlotKinds[i];
            if (cb[i].kind == closureKind && cb[i].kind != 0) {
                deliveryKinds[i] = cb[i].kind;
            } else if (cb[i].kind == 0) {
                deliveryKinds[i] = 0;
            } else if (closureKind == 0) {
                rs.restoreStackRangePoint(outerSaved);
                rs.pushStackRootRange(lists, n_args, /*hpointer_mask=*/~uint64_t(0));
                rs.pushStackRootRange(&closureHP, 1, 1);
                if (i > 0) {
                    rs.pushStackRootRange(prebox, i,
                                          /*hpointer_mask=*/~uint64_t(0));
                }
                if (resultKind == 0 && !results.empty()) {
                    rs.pushStackRootRange(
                        reinterpret_cast<HPointer*>(results.data()),
                        results.size(), /*hpointer_mask=*/~uint64_t(0));
                }
                // REP_BOX_002 (plans/primitive-boxing-zero.md §6): a kind-0 callback slot given a raw element. No
                // program reaches this now (the corpus and self-build censuses count 0); with
                // ECO_FORBID_PRIMITIVE_BOXES at 1 a box made here aborts.
                prebox[i] = Elm::alloc::boxElement(cb[i].head, cb[i].kind);
                deliveryKinds[i] = 0;
            } else {
                deliveryKinds[i] = cb[i].kind;
            }
        }

        // `lists` is rooted and `listCurrentAt` does not allocate, so these elements are current, and
        // there is no GC point between here and the closure call.
        for (int i = 0; i < n_args; ++i) {
            if (deliveryKinds[i] == 0 && cb[i].kind == 0) {
                ConsBits fresh;
                listCurrentAt(lists[i], idxs[i], fresh);
                prebox[i] = fresh.head.p;
            }
        }

        // Each argument in its delivery kind: an encoded HPointer, or the raw Int, Float or Char bits.
        uint64_t typedArgs[kMaxArgs];
        for (int i = 0; i < n_args; ++i) {
            if (deliveryKinds[i] == 0) {
                typedArgs[i] = static_cast<uint64_t>(Export::encode(prebox[i]));
            } else if (deliveryKinds[i] == 1) {
                typedArgs[i] = static_cast<uint64_t>(cb[i].head.i);
            } else if (deliveryKinds[i] == 2) {
                double f = cb[i].head.f;
                std::memcpy(&typedArgs[i], &f, sizeof(uint64_t));
            } else {
                typedArgs[i] = static_cast<uint64_t>(cb[i].head.c);
            }
        }

        // Kinds past `n_args` are not read.
        Elm::EvalParamLayoutN<kMaxArgs> lb{};
        lb.num_params = static_cast<unsigned short>(n_args);
        lb.result_kind = resultKind;
        for (int i = 0; i < n_args; ++i) lb.kinds[i] = deliveryKinds[i];

        rs.restoreStackRangePoint(outerSaved);
        rs.pushStackRootRange(lists, n_args, /*hpointer_mask=*/~uint64_t(0));
        rs.pushStackRootRange(&closureHP, 1, 1);
        if (resultKind == 0 && !results.empty()) {
            rs.pushStackRootRange(reinterpret_cast<HPointer*>(results.data()),
                                  results.size(),
                                  /*hpointer_mask=*/~uint64_t(0));
        }

        HPtr cl = HPtr::fromBits(Export::encode(closureHP));
        const auto* layout = Elm::asLayout(&lb);
        // `eco_apply_closure_eval` applies the arguments across the closure's stages when it takes fewer
        // than `n_args` at this one; an entry requiring an exact fit would assert.
        eco_apply_closure_eval(cl, reinterpret_cast<int64_t*>(typedArgs),
                               static_cast<uint32_t>(n_args),
                               layout, &resultSlot, resultKind);
        appendClosureResult(results, &resultSlot, resultKind);

        // Step from the rooted positions, not from `cb[i].tail`, which the closure call may have left
        // stale.
        for (int i = 0; i < n_args; ++i) listStepAt(lists[i], idxs[i]);
    }

    rs.restoreStackRangePoint(outerSaved);
    if (resultKind == 0 && !results.empty()) {
        rs.pushStackRootRange(reinterpret_cast<HPointer*>(results.data()),
                              results.size(),
                              /*hpointer_mask=*/~uint64_t(0));
    }
    HPointer listResult = unboxableVectorToList(results, resultKind);
    rs.restoreStackRangePoint(outerSaved);
    return listResult;
}

/// Appends the elements of `list`, first to last, to `out`, each in its own slot kind: a boxed element
/// rooted, an unboxed one as its raw bits. Allocates nothing on the heap, so it is not a GC point.
void listToElems(HPointer list, alloc::RootedElems& out) {
    // The spine walk finishes before `out` sees anything, so the cursor's HPointers stay current.
    std::vector<std::pair<Unboxable, uint8_t>> entries;
    for (alloc::ListCursor c(list); !c.done(); c.next()) {
        entries.emplace_back(c.current(), c.currentKind());
    }
    for (const auto& [head, kind] : entries) out.push(head, kind);
}

/// Returns the list of the elements of `elems` in the order `indices` gives, each with its own slot kind:
/// element `indices[0]` first. A GC point.
HPointer listFromPermutation(const std::vector<size_t>& indices, const alloc::RootedElems& elems) {
    // Nothing allocates while the copy is made, so its boxed values stay current until
    // `listFromUnboxables` roots them.
    std::vector<std::pair<Unboxable, u8>> perm;
    perm.reserve(indices.size());
    for (size_t idx : indices) perm.emplace_back(elems.get(idx), elems.kind(idx));
    return alloc::listFromUnboxables(perm);
}

/// The raw word of element `i` of `elems` for a closure argument slot of kind `slotKind`: a boxed
/// element encoded, an unboxed one as its raw bits (a Char masked to its 32 bits), unboxed from its heap
/// object when the element is boxed and the slot is not. An unboxed element for a boxed slot is the
/// caller's to box (`DirectCall::box`); an unboxed element for a slot of another unboxed kind is a defect.
uint64_t elemWordForSlot(const alloc::RootedElems& elems, size_t i, uint32_t slotKind) {
    const u8 k = elems.kind(i);
    const Unboxable u = elems.get(i);
    if (k == 0) return Elm::DirectCall::unbox(Export::encode(u.p), slotKind);
    if (slotKind != 0 && slotKind != k) canonicalKindDefect("a list element of one kind for a slot of another", "List.sortBy/sortWith");
    uint64_t bits;
    std::memcpy(&bits, &u, sizeof(bits));
    return k == 3 ? (bits & 0xFFFFFFFFull) : bits;
}

// The bodies of the `List.map2` to `map5` exports, for a result kind `wantedKind` as `kernelListMapN` takes it.

HPtr listMap2(HPtr closure, HPtr xs, HPtr ys, int wantedKind) {
    HPointer lists[2] = {
        Export::decode(xs.toBits()),
        Export::decode(ys.toBits()),
    };
    HPointer closureHP = Export::decode(closure.toBits());
    HPointer result = kernelListMapN(2, lists, closureHP, wantedKind);
    return HPtr::fromBits(Export::encode(result));
}

HPtr listMap3(HPtr closure, HPtr xs, HPtr ys, HPtr zs, int wantedKind) {
    HPointer lists[3] = {
        Export::decode(xs.toBits()),
        Export::decode(ys.toBits()),
        Export::decode(zs.toBits()),
    };
    HPointer closureHP = Export::decode(closure.toBits());
    HPointer result = kernelListMapN(3, lists, closureHP, wantedKind);
    return HPtr::fromBits(Export::encode(result));
}

HPtr listMap4(HPtr closure, HPtr ws, HPtr xs, HPtr ys, HPtr zs, int wantedKind) {
    HPointer lists[4] = {
        Export::decode(ws.toBits()),
        Export::decode(xs.toBits()),
        Export::decode(ys.toBits()),
        Export::decode(zs.toBits()),
    };
    HPointer closureHP = Export::decode(closure.toBits());
    HPointer result = kernelListMapN(4, lists, closureHP, wantedKind);
    return HPtr::fromBits(Export::encode(result));
}

HPtr listMap5(HPtr closure, HPtr vs, HPtr ws, HPtr xs, HPtr ys, HPtr zs, int wantedKind) {
    HPointer lists[5] = {
        Export::decode(vs.toBits()),
        Export::decode(ws.toBits()),
        Export::decode(xs.toBits()),
        Export::decode(ys.toBits()),
        Export::decode(zs.toBits()),
    };
    HPointer closureHP = Export::decode(closure.toBits());
    HPointer result = kernelListMapN(5, lists, closureHP, wantedKind);
    return HPtr::fromBits(Export::encode(result));
}

} // anonymous namespace

extern "C" {

// The head is stored boxed; the `_Int`, `_Float` and `_Char` variants below store theirs unboxed.
HPtr Elm_Kernel_List_cons(HPtr head, HPtr tail) {
    uint64_t head_bits = head.toBits();
    uint64_t tail_bits = tail.toBits();
    Unboxable headVal;
    headVal.p = Export::decode(head_bits);
    HPointer result = List::cons(headVal, Export::decode(tail_bits), true);
    return HPtr::fromBits(Export::encode(result));
}

// Each variant stores its head unboxed, with slot kind 1 (Int), 2 (Float) or 3 (Char) in the cell.
HPtr Elm_Kernel_List_cons_Int(int64_t head, HPtr tail) {
    HPointer result = alloc::cons(alloc::unboxedInt(head), Export::decode(tail.toBits()),
                                  /*head_kind=*/static_cast<uint8_t>(1));
    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_List_cons_Float(double head, HPtr tail) {
    HPointer result = alloc::cons(alloc::unboxedFloat(head), Export::decode(tail.toBits()),
                                  /*head_kind=*/static_cast<uint8_t>(2));
    return HPtr::fromBits(Export::encode(result));
}

// The code point is the low 32 bits of `head_raw`; the parameter is 64 bits wide and the upper bits are
// ignored.
HPtr Elm_Kernel_List_cons_Char(uint64_t head_raw, HPtr tail) {
    HPointer result = alloc::cons(alloc::unboxedChar(static_cast<u32>(head_raw & 0xFFFFFFFFu)), Export::decode(tail.toBits()),
                                  /*head_kind=*/static_cast<uint8_t>(3));
    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_List_fromArray(HPtr array) {
    uint64_t array_bits = array.toBits();
    HPointer hp = Export::decode(array_bits);
    if (hp.ptr_ind != 0) {
        return array;
    }

    void* arr_ptr = Export::toPtr(array_bits);
    if (!arr_ptr) {
        return HPtr::fromBits(Export::encode(alloc::listNil()));
    }

    Header* hdr = static_cast<Header*>(arr_ptr);

    // A list is returned as it is: kernels such as `String.split` already return lists here, and the
    // kernel is typed `List a -> List a`, so nothing else can reach it.
    assert((hdr->tag == Tag_Cons || hdr->tag == Tag_ConsChunk) && "List.fromArray: argument is not a list");
    (void)hdr;
    return array;
}

HPtr Elm_Kernel_List_toArray(HPtr list) {
    uint64_t list_bits = list.toBits();
    // A list is returned as it is, for the same reason as in `List.fromArray`.
    HPointer hp = Export::decode(list_bits);
    if (hp.ptr_ind != 0) {
        return list;
    }
    void* ptr = Export::toPtr(list_bits);
    if (ptr) {
        Header* hdr = static_cast<Header*>(ptr);
        if (hdr->tag == Tag_Cons || hdr->tag == Tag_ConsChunk) {
            return list;
        }
    }

    // A heap object that is not a list node reaches here; `ListCursor` would end its walk at it at once,
    // so the result is an Array of length 0.
    return HPtr::fromBits(Export::encode(alloc::allocArray(0)));
}

//===----------------------------------------------------------------------===//
// Higher-order List functions (implemented with closure calling)
//===----------------------------------------------------------------------===//


// The unsuffixed forms keep the closure's result kind; the `_Int`, `_Float` and `_Char` forms store every
// result in that kind (see the file comment).

HPtr Elm_Kernel_List_map2(HPtr closure, HPtr xs, HPtr ys) {
    return listMap2(closure, xs, ys, kKeepResultKind);
}
HPtr Elm_Kernel_List_map2_Int(HPtr closure, HPtr xs, HPtr ys) { return listMap2(closure, xs, ys, 1); }
HPtr Elm_Kernel_List_map2_Float(HPtr closure, HPtr xs, HPtr ys) { return listMap2(closure, xs, ys, 2); }
HPtr Elm_Kernel_List_map2_Char(HPtr closure, HPtr xs, HPtr ys) { return listMap2(closure, xs, ys, 3); }

HPtr Elm_Kernel_List_map3(HPtr closure, HPtr xs, HPtr ys, HPtr zs) {
    return listMap3(closure, xs, ys, zs, kKeepResultKind);
}
HPtr Elm_Kernel_List_map3_Int(HPtr closure, HPtr xs, HPtr ys, HPtr zs) {
    return listMap3(closure, xs, ys, zs, 1);
}
HPtr Elm_Kernel_List_map3_Float(HPtr closure, HPtr xs, HPtr ys, HPtr zs) {
    return listMap3(closure, xs, ys, zs, 2);
}
HPtr Elm_Kernel_List_map3_Char(HPtr closure, HPtr xs, HPtr ys, HPtr zs) {
    return listMap3(closure, xs, ys, zs, 3);
}

HPtr Elm_Kernel_List_map4(HPtr closure, HPtr ws, HPtr xs, HPtr ys, HPtr zs) {
    return listMap4(closure, ws, xs, ys, zs, kKeepResultKind);
}
HPtr Elm_Kernel_List_map4_Int(HPtr closure, HPtr ws, HPtr xs, HPtr ys, HPtr zs) {
    return listMap4(closure, ws, xs, ys, zs, 1);
}
HPtr Elm_Kernel_List_map4_Float(HPtr closure, HPtr ws, HPtr xs, HPtr ys, HPtr zs) {
    return listMap4(closure, ws, xs, ys, zs, 2);
}
HPtr Elm_Kernel_List_map4_Char(HPtr closure, HPtr ws, HPtr xs, HPtr ys, HPtr zs) {
    return listMap4(closure, ws, xs, ys, zs, 3);
}

HPtr Elm_Kernel_List_map5(HPtr closure, HPtr vs, HPtr ws,
                           HPtr xs, HPtr ys, HPtr zs) {
    return listMap5(closure, vs, ws, xs, ys, zs, kKeepResultKind);
}
HPtr Elm_Kernel_List_map5_Int(HPtr closure, HPtr vs, HPtr ws, HPtr xs, HPtr ys, HPtr zs) {
    return listMap5(closure, vs, ws, xs, ys, zs, 1);
}
HPtr Elm_Kernel_List_map5_Float(HPtr closure, HPtr vs, HPtr ws, HPtr xs, HPtr ys, HPtr zs) {
    return listMap5(closure, vs, ws, xs, ys, zs, 2);
}
HPtr Elm_Kernel_List_map5_Char(HPtr closure, HPtr vs, HPtr ws, HPtr xs, HPtr ys, HPtr zs) {
    return listMap5(closure, vs, ws, xs, ys, zs, 3);
}

// ============================================================================
// Closure-free combinators: `reverse`, `append`, `concat`, `take`, `drop`.
//
// Each forwards to the `ListOps` function of the same name, which gives its contract. The results keep
// their elements' slot kinds, and a list one of them builds may be chunk views when chunk production is
// enabled.
// ============================================================================

HPtr Elm_Kernel_List_reverse(HPtr list) {
    HPointer result = Elm::ListOps::reverse(Export::decode(list.toBits()));
    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_List_append(HPtr a, HPtr b) {
    HPointer result = Elm::ListOps::append(Export::decode(a.toBits()),
                                           Export::decode(b.toBits()));
    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_List_concat(HPtr listOfLists) {
    HPointer result = Elm::ListOps::concat(Export::decode(listOfLists.toBits()));
    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_List_take(int64_t n, HPtr list) {
    HPointer result = Elm::ListOps::take(n, Export::decode(list.toBits()));
    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_List_drop(int64_t n, HPtr list) {
    HPointer result = Elm::ListOps::drop(n, Export::decode(list.toBits()));
    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_List_sortBy(HPtr closure, HPtr list) {
    auto& allocator = Allocator::instance();

    // Every element in its own kind, the boxed ones rooted. Made before `saved` below, so that restoring
    // to `saved` never pops its record.
    alloc::RootedElems elems;
    listToElems(Export::decode(list.toBits()), elems);
    if (elems.empty()) {
        return HPtr::fromBits(Export::encode(alloc::listNil()));
    }
    const size_t n = elems.size();

    HPointer closureHP = Export::decode(closure.toBits());

    auto& rs = allocator.getRootSet();
    size_t saved = rs.stackRangePoint();
    rs.pushStackRootRange(&closureHP, 1, 1);

    // `keys` has its final size from the start, Nil-filled (a constant, which a collection skips), so
    // one root range covers it throughout.
    std::vector<HPointer> keys(n, alloc::listNil());
    rs.pushStackRootRange(keys.data(), n, /*hpointer_mask=*/~uint64_t(0));

    // The key of every element, each element passed in the kind the key function's slot takes. An Int,
    // Float or Char key comes back raw and is kept raw in `rawKeys`, `keyKind` saying which; any other
    // key is boxed, in `keys`. Through DirectCall (DirectCall.hpp) when the key function fits it, else
    // through `eco_apply_closure_eval` with each argument's kind in a layout.
    std::vector<uint64_t> rawKeys;
    uint32_t keyKind = 0;
    bool direct = false;
    {
        Elm::DirectCall dc(&closureHP, 1);
        if (dc.ok()) {
            direct = true;
            const uint32_t ak = dc.argKind(0);
            keyKind = dc.resultKind();
            if (keyKind != 0) rawKeys.resize(n);
            for (size_t i = 0; i < n; ++i) {
                uint64_t args[1] = { elemWordForSlot(elems, i, ak) };
                // An unboxed element for a boxed slot: the key function's ABI takes it boxed.
                if (ak == 0 && elems.kind(i) != 0) args[0] = Elm::DirectCall::box(args[0], elems.kind(i));
                uint64_t k = dc.call(args);
                if (keyKind == 0) keys[i] = Export::decode(k);
                else rawKeys[i] = k;
            }
        }
    }
    if (!direct) {
        // A key function `a -> comparable` is exactly saturated by one argument (a comparable is never a
        // function), which `eco_apply_closure_eval` requires for a primitive result kind.
        const Closure* c = static_cast<const Closure*>(Allocator::resolveFast(closureHP));
        if (c && c->max_values - c->n_values == 1) keyKind = c->result_kind;
        assert((!c || c->max_values - c->n_values == 1) && "List.sortBy: the key function takes more than one argument");
        if (keyKind != 0) rawKeys.resize(n);
        for (size_t i = 0; i < n; ++i) {
            const u8 k = elems.kind(i);
            EvalParamLayoutN<1> lb{};
            lb.num_params = 1;
            lb.kinds[0] = k;
            int64_t arg[1] = { static_cast<int64_t>(elemWordForSlot(elems, i, k)) };
            uint64_t slot = 0;
            eco_apply_closure_eval(HPtr::fromBits(Export::encode(closureHP)), arg, 1, asLayout(&lb), &slot,
                                   static_cast<uint8_t>(keyKind));
            if (keyKind == 0) keys[i] = Export::decode(slot);
            else rawKeys[i] = keyKind == 3 ? (slot & 0xFFFFFFFFull) : slot;
        }
    }

    // Indices are sorted rather than the elements, and stably, so elements with equal keys keep their
    // order. Raw keys are ordered as `Utils::compare` orders their boxed values: Ints signed, Floats by
    // `Utils::compareFloat` (NaN above everything, -0.0 equal to 0.0), Chars by code point.
    std::vector<size_t> indices(n);
    std::iota(indices.begin(), indices.end(), 0);
    if (keyKind == 1) {
        std::stable_sort(indices.begin(), indices.end(), [&](size_t a, size_t b) {
            return static_cast<int64_t>(rawKeys[a]) < static_cast<int64_t>(rawKeys[b]);
        });
    } else if (keyKind == 2) {
        std::stable_sort(indices.begin(), indices.end(), [&](size_t a, size_t b) {
            double x, y;
            std::memcpy(&x, &rawKeys[a], sizeof(x));
            std::memcpy(&y, &rawKeys[b], sizeof(y));
            return Utils::compareFloat(x, y) < 0;
        });
    } else if (keyKind == 3) {
        std::stable_sort(indices.begin(), indices.end(), [&](size_t a, size_t b) {
            return static_cast<uint32_t>(rawKeys[a]) < static_cast<uint32_t>(rawKeys[b]);
        });
    } else std::stable_sort(indices.begin(), indices.end(), [&](size_t a, size_t b) {
        // A key may be an embedded constant, such as the empty String or `[]`, which `Allocator::resolve`
        // must not be given, so a constant key is passed as null. `Utils::cmp3` orders a null below any
        // non-null value except a String of length 0, which it equals.
        void* keyA = alloc::isConstant(keys[a]) ? nullptr
                                                : Allocator::resolveFast(keys[a]);
        void* keyB = alloc::isConstant(keys[b]) ? nullptr
                                                : Allocator::resolveFast(keys[b]);
        HPointer orderHP = Utils::compare(keyA, keyB);
        // The Order is an embedded constant; its constructor is read from the word, not resolved.
        return eco_get_tag(HPtr::fromHPointer(orderHP)) == 0;  // LT
    });

    rs.restoreStackRangePoint(saved);

    HPointer result = listFromPermutation(indices, elems);
    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_List_sortWith(HPtr closure, HPtr list) {
    auto& allocator = Allocator::instance();

    // As in `List.sortBy`: every element in its own kind, made before `saved`.
    alloc::RootedElems elems;
    listToElems(Export::decode(list.toBits()), elems);
    if (elems.empty()) {
        return HPtr::fromBits(Export::encode(alloc::listNil()));
    }

    HPointer closureHP = Export::decode(closure.toBits());

    auto& rs = allocator.getRootSet();
    size_t saved = rs.stackRangePoint();
    rs.pushStackRootRange(&closureHP, 1, 1);
    // The boxes of the two arguments when the comparator's slots are boxed and the elements are not
    // (the comparator's ABI): rooted, because boxing the second may collect and move the first.
    HPointer boxedArgs[2] = { alloc::listNil(), alloc::listNil() };
    rs.pushStackRootRange(boxedArgs, 2, /*hpointer_mask=*/3);

    // Indices are sorted rather than the elements: `std::stable_sort` moves what it sorts through a
    // temporary buffer the root set cannot see, which a GC inside the comparator would leave stale.
    std::vector<size_t> indices(elems.size());
    std::iota(indices.begin(), indices.end(), 0);

    // Each element is passed in the kind the comparator's slot takes. The Order comes back as its
    // constant word. Through DirectCall (DirectCall.hpp) when the comparator fits it, else through
    // `eco_apply_closure_eval` with each argument's kind in a layout, which also applies a comparator
    // curried over two stages. The DirectCall's root range is pushed after `saved`'s and popped before
    // them; the comparator's own ranges nest inside it.
    bool direct = false;
    {
        Elm::DirectCall dc(&closureHP, 2);
        if (dc.ok() && dc.resultKind() == 0) {
            direct = true;
            const uint32_t ak[2] = { dc.argKind(0), dc.argKind(1) };
            std::stable_sort(indices.begin(), indices.end(), [&](size_t ia, size_t ib) {
                const size_t idx[2] = { ia, ib };
                for (int j = 0; j < 2; ++j) {
                    const u8 k = elems.kind(idx[j]);
                    if (ak[j] == 0 && k != 0)
                        boxedArgs[j] = Export::decode(Elm::DirectCall::box(elemWordForSlot(elems, idx[j], k), k));
                }
                // Read after the boxing above, which may have collected.
                uint64_t args[2];
                for (int j = 0; j < 2; ++j) {
                    args[j] = (ak[j] == 0 && elems.kind(idx[j]) != 0) ? Export::encode(boxedArgs[j])
                                                                      : elemWordForSlot(elems, idx[j], ak[j]);
                }
                bool lt = eco_get_tag(HPtr::fromBits(dc.call(args))) == 0;  // LT means a < b
                boxedArgs[0] = boxedArgs[1] = alloc::listNil();
                return lt;
            });
        }
    }
    if (!direct) std::stable_sort(indices.begin(), indices.end(), [&](size_t ia, size_t ib) {
        EvalParamLayoutN<2> lb{};
        lb.num_params = 2;
        lb.kinds[0] = elems.kind(ia);
        lb.kinds[1] = elems.kind(ib);
        int64_t args[2] = { static_cast<int64_t>(elemWordForSlot(elems, ia, lb.kinds[0])),
                            static_cast<int64_t>(elemWordForSlot(elems, ib, lb.kinds[1])) };
        uint64_t order = 0;
        eco_apply_closure_eval(HPtr::fromBits(Export::encode(closureHP)), args, 2, asLayout(&lb), &order, 0);
        // The Order is an embedded constant; its constructor is read from the word, not resolved.
        return eco_get_tag(HPtr::fromBits(order)) == 0;  // LT means a < b
    });

    rs.restoreStackRangePoint(saved);

    HPointer result = listFromPermutation(indices, elems);
    return HPtr::fromBits(Export::encode(result));
}

} // extern "C"
