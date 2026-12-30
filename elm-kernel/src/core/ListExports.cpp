// `KernelExports.h` declares the C functions of elm/core's `List` kernel, and this file defines them for native
// programs. The compiler turns many uses of the kernel into code of its own, and calls these functions for others.
// JavaScript output and the JVM back end have their own versions.
//
// Some of the functions only pass their arguments on. `map2` to `map5`, `sortBy` and `sortWith` do more, because each
// calls an Elm closure on list elements many times. Most of the file is about doing that without losing an element to
// the garbage collector, or passing or storing one in the wrong form.
//
// A list is a chain of nodes, each a list cell with one element or a chunk view that stands for a run of them
// (`allocator/HeapHelpers.hpp`). Each element has a *slot kind* that says how it is stored: 0 for a boxed value, which
// is an `HPointer`, 1 for a raw Int, 2 for a raw Float and 3 for a raw Char. Three facts shape the code.
//
// - A call of an Elm closure is a GC point, as is the making of a list cell: it may move heap objects, and leave stale
//   any `HPointer` that is not in a root. So the code here walks a list without a GC point, or walks it from a position
//   that is a root. The `HPointer`s it needs after a GC point are in root ranges, and a range over a vector is pushed
//   again after the vector may have reallocated.
//
// - A closure records the kind in which it takes each argument, and the kind in which it returns its result. Both are
//   the kinds of its Elm types, so normally an element already has the kind that the closure takes. If a raw element
//   meets an argument that is taken boxed, a heap object is made for it, and by default the making of one aborts the
//   program (`allocator/BoxPolicy.hpp`).
//
//   Compiled code reads the elements of a `List Int` as raw Ints without looking at their kinds, and likewise for
//   Floats and Chars. So when the compiler calls one of `map2` to `map5` for a result list whose elements have such a
//   type, it calls the function whose name ends in `_Int`, `_Float` or `_Char`. These ask the closure for a raw result,
//   and abort if it returns a boxed one. The functions without a suffix store results in the kind that the closure's
//   header gives, or boxed if the closure needs still more arguments, because each result is then a function.
//
// - A sort only reorders, so a sorted list keeps the slot kind of each element. `sortBy` and `sortWith` copy the
//   elements into a `RootedElems`, sort their indices, and build the result from the same elements.
//
// Where it can, a closure is called through a `DirectCall`, which reads the closure's header once for all the calls.
// Otherwise it is called through `eco_apply_closure_eval`, which also serves when the new arguments do not exactly
// complete the closure.
//
// In JavaScript, `List.fromArray` and `List.toArray` convert between lists and arrays, for kernels that work on arrays.
// Here kernels such as `String.split` and `String.join` give and take lists, and both functions return the list they
// are given.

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

/// A copy of one list element, taken from its node.
///
/// A raw `head` stays good after a GC point. A boxed one is an `HPointer` that is not a root, so it is then stale, and
/// so is `tail`.
struct ConsBits {
    Unboxable head;
    HPointer  tail;  ///< The rest of the list after a list cell; `[]` for an element of a chunk view. Nothing reads it.
    uint8_t   kind;  ///< The slot kind of `head`.
};

// The two functions below work on a position in a list. It is a node of the list and an index into the node's run of
// elements, which is 0 for a list cell. They hold no address between calls, so a position stays good across a GC point
// if its node is in a root.

/// Copies the element at the position (`node`, `idx`) into `out` and returns true, or returns false at the end of the
/// list and leaves `out` alone. Never collects.
///
/// If `idx` is past the end of a chunk view's run, the position is first moved to the start of the next node that has
/// an element, or to the end of the list. The list also ends at an embedded constant other than `[]`, and at an object
/// that is not a list node.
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
            out.tail = alloc::listNil();
            out.kind = static_cast<uint8_t>(hdr->unboxed & 0x3);
            return true;
        }
        return false;
    }
}

/// Moves the position (`node`, `idx`) past its element. Never collects.
///
/// After a list cell it is at the start of the next node. In a chunk view only `idx` changes, and `listCurrentAt` goes
/// on to the next node when the run is used up. So call `listCurrentAt` between two calls of this: at the end of a run,
/// two in a row pass over only one element. An object that is not a list node ends the list, by setting `node` to `[]`.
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
// Calling a mapper closure with raw arguments.
//
// When `listMapNDirect` does not do the work, `kernelListMapN` describes the kinds of the arguments it passes in an
// `EvalParamLayout`, and calls through `eco_apply_closure_eval`. That function applies the arguments stage by stage if
// the closure is curried, and writes the result into a slot, in the kind it is asked for.
//===----------------------------------------------------------------------===//

/// A copy of the parts of a closure's header that say how it is called.
///
/// The closure may move at a GC point, but these values stay the same.
struct ClosureMeta {
    Elm::ClosureKinds ks;  ///< The kind of each argument, the captured ones first.
    uint8_t  result_kind;  ///< The kind in which the closure's evaluator returns its result.
    uint32_t max_values;   ///< The number of arguments the evaluator takes, captured ones included.
    uint32_t n_values;     ///< The number of arguments captured so far.
};

/// Returns the call metadata of the closure that `closureHP` refers to. It must refer to a closure, not to an embedded
/// constant. Never collects.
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

/// Returns the kind in which the closure described by `meta` takes new argument `i`, counting from 0 after the captured
/// ones.
///
/// If the closure is curried and `i` is past the arguments that its evaluator takes, the argument is for a later stage.
/// Its kind is not recorded here, and the result is 0.
inline uint8_t closureNewArgKind(const ClosureMeta& meta, uint32_t i) {
    return static_cast<uint8_t>(Elm::closureKindAt(meta.ks, meta.n_values + i));
}

/// Appends to `out` the result that `eco_apply_closure_eval` wrote to `result_storage` when asked for `result_kind`,
/// which must be at most 3. Never collects.
///
/// `out` may reallocate, so a root range over its buffer must be pushed again before the next GC point.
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
            // Only 32 bits were written, a code point.
            uint32_t c;
            std::memcpy(&c, result_storage, sizeof(uint32_t));
            v = alloc::unboxedChar(c);
            break;
        }
    }
    out.push_back(v);
}

/// Returns the list of the values in `vec`, first to last, as list cells that all have the slot kind in the low 2 bits
/// of `result_kind`. A GC point unless `vec` is empty.
///
/// If the kind is 0, the caller must have a root range over the buffer of `vec`, because each cell made may move the
/// values not yet used.
inline HPointer unboxableVectorToList(const std::vector<Unboxable>& vec,
                                       uint8_t result_kind) {
    HPointer result = alloc::listNil();
    for (auto it = vec.rbegin(); it != vec.rend(); ++it) {
        result = alloc::cons(*it, result, static_cast<u8>(result_kind & 0x3));
    }
    return result;
}

/// The `wantedKind` that leaves the slot kind of the results to the closure, as `kernelListMapN` describes.
constexpr int kKeepResultKind = -1;

/// Does the work of `kernelListMapN` through one `DirectCall`, if the closure allows it.
///
/// If it does, sets `out` to the list of results, whose cells have slot kind `resultKind`, and returns true. `out` is
/// not rooted, and each `lists[i]` may have been moved along its list. Otherwise returns false, having called nothing
/// and changed nothing. That is so if `DirectCall` does not take the closure with `n_args` arguments, or if the closure
/// returns a raw result of a kind other than `resultKind`.
///
/// `n_args` must be at most 5, and `closureHP` must refer to a closure. A GC point if it returns true and there is a
/// result. `lists` and `closureHP` are roots during the call, so the caller need not root them.
///
/// Aborts if the closure returns its result boxed and `resultKind` is not 0, or if it takes an argument raw and the
/// element is boxed. An element that is raw where the closure takes it boxed goes through `alloc::boxElement`, which
/// aborts too by default.
static bool listMapNDirect(int n_args, HPointer* lists, HPointer& closureHP, uint8_t resultKind,
                           HPointer& out) {
    // The most input lists any `List.mapN` export passes.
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
                    // All the boxing is done before any argument is taken, because each box made may leave stale the
                    // boxed elements already read.
                    prebox[i] = alloc::boxElement(cb[i].head, cb[i].kind);
                    boxed = true;
                }
            }
            if (boxed) readAll();   // The boxed elements may be stale after the boxing.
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
            // A closure returns an Int, Float or Char raw, so a boxed result for a list of them is a defect. It is not
            // converted.
            if (rc == 0 && resultKind != 0) canonicalKindDefect("a closure returned an Int, Float or Char boxed", "kernelListMapN");
            Unboxable v;
            switch (resultKind) {
                case 0: v.p = Export::decode(r); break;
                case 3: v = alloc::unboxedChar(static_cast<uint32_t>(r)); break;
                default: v.i = static_cast<int64_t>(r); break;
            }
            if (count == results.size()) {
                // The new slots are `[]`, which the collector skips, so the range can cover the whole vector.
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
        // Shrinking the vector does not move its buffer or change the words past `count`, so the root range pushed over
        // it stays good while the list is built.
        results.resize(count);
        if (fits) out = unboxableVectorToList(results, resultKind);
        rs.restoreStackRangePoint(afterCall);
    }
    rs.restoreStackRangePoint(saved);
    return fits;
}

/// Returns the list of the results of calling the closure `closureHP` with one element from each of the `n_args` lists
/// in `lists`, position by position. The result is as long as the shortest list, and is made of list cells. The closure
/// is called once per position, in order.
///
/// `n_args` must be 2 to 5, which is asserted, and `closureHP` must refer to a closure.
///
/// `wantedKind` is the slot kind of every element of the result, 0 to 3. If it is 1 to 3, a closure that returns its
/// result boxed aborts the process. With `kKeepResultKind` the kind is the one in the closure's header, or 0 if
/// `n_args` arguments are too few for its evaluator, since each result is then a function. If the closure is curried,
/// and its evaluator takes fewer than `n_args`, the header describes only the first stage.
///
/// An element is passed in its own slot kind, except that a raw one goes through `alloc::boxElement` if the closure
/// takes that argument boxed, or if the argument is for a later stage of a curried closure. By default that aborts the
/// process. A boxed element must not meet an argument that the closure takes raw: `listMapNDirect` aborts on it, and
/// the general path reads the value out of the element's object.
///
/// A GC point. `lists` and `closureHP` are roots during the call, and are written to: a collection corrects them, and
/// each `lists[i]` may be moved along its list. The result is not rooted.
HPointer kernelListMapN(int n_args, HPointer* lists, HPointer& closureHP, int wantedKind) {
    // The most input lists any `List.mapN` export passes.
    constexpr int kMaxArgs = 5;
    assert(n_args >= 2 && n_args <= kMaxArgs && "kernelListMapN: n_args must be 2 to 5");

    auto& allocator = Allocator::instance();
    auto& rs = allocator.getRootSet();

    ClosureMeta meta = readClosureMeta(closureHP);
    uint8_t closureSlotKinds[kMaxArgs] = {0};
    for (int i = 0; i < n_args; ++i) {
        closureSlotKinds[i] = closureNewArgKind(meta, static_cast<uint32_t>(i));
    }
    assert(wantedKind >= kKeepResultKind && wantedKind <= 3 && "kernelListMapN: bad wantedKind");
    // The compiler merges a lambda such as `\a b -> \c -> ...` into one closure of three parameters. Called with two
    // arguments it gives a partial application, which is a function and so boxed, whatever the kind in its header.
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

    // Room for a result of any kind.
    union ResultSlot {
        int64_t  i;
        double   f;
        uint32_t c;   // A Char is written as 32 bits.
        HPtr     p;
        uint64_t bits;
    } resultSlot{};

    // The index half of each list's position. The node half is `lists[i]`, which is a root.
    uint32_t idxs[kMaxArgs] = {0};
    ConsBits cb[kMaxArgs];

    auto readAll = [&]() -> bool {
        for (int i = 0; i < n_args; ++i) {
            if (!listCurrentAt(lists[i], idxs[i], cb[i])) return false;
        }
        return true;
    };

    while (readAll()) {

        // Boxes the raw elements for which the closure's kind is 0. Before each one the root ranges are pushed again,
        // so that they cover the boxes made so far and, if the results are boxed, the results so far.
        //
        // An element that is already boxed is not taken from `cb` here. Boxing an earlier element may have left the
        // copy in `cb` stale, and a stale word must not be put in a root. Its `prebox` slot stays null, which the
        // collector skips, until all the boxing is done.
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
                prebox[i] = Elm::alloc::boxElement(cb[i].head, cb[i].kind);
                deliveryKinds[i] = 0;
            } else {
                deliveryKinds[i] = cb[i].kind;
            }
        }

        // Reads the boxed elements again. `lists` is rooted, so they are current, and there is no GC point from here to
        // the closure call.
        for (int i = 0; i < n_args; ++i) {
            if (deliveryKinds[i] == 0 && cb[i].kind == 0) {
                ConsBits fresh;
                listCurrentAt(lists[i], idxs[i], fresh);
                prebox[i] = fresh.head.p;
            }
        }

        // Each argument as a word of its delivery kind: the bits of an `HPointer`, or of the raw value.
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
        // This also takes a closure whose evaluator needs more or fewer than `n_args` arguments, which a function for
        // saturated calls would reject.
        eco_apply_closure_eval(cl, reinterpret_cast<int64_t*>(typedArgs),
                               static_cast<uint32_t>(n_args),
                               layout, &resultSlot, resultKind);
        appendClosureResult(results, &resultSlot, resultKind);

        // This steps from the rooted positions, because the call may have left `cb[i].tail` stale.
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

/// Appends the elements of `list`, first to last, to `out`, each with its own slot kind. Never collects.
void listToElems(HPointer list, alloc::RootedElems& out) {
    std::vector<std::pair<Unboxable, uint8_t>> entries;
    for (alloc::ListCursor c(list); !c.done(); c.next()) {
        entries.emplace_back(c.current(), c.currentKind());
    }
    for (const auto& [head, kind] : entries) out.push(head, kind);
}

/// Returns the list of the elements of `elems` in the order that `indices` gives, `elems.get(indices[0])` first, each
/// with its own slot kind. Each index must be less than `elems.size()`. A GC point unless `indices` is empty.
HPointer listFromPermutation(const std::vector<size_t>& indices, const alloc::RootedElems& elems) {
    // The boxed values in `perm` are not roots, but there is no GC point before `listFromUnboxables` roots its own
    // copy.
    std::vector<std::pair<Unboxable, u8>> perm;
    perm.reserve(indices.size());
    for (size_t idx : indices) perm.emplace_back(elems.get(idx), elems.kind(idx));
    return alloc::listFromUnboxables(perm);
}

/// Returns element `i` of `elems` as a word for a closure argument of kind `slotKind`. Never collects.
///
/// A boxed element gives the bits of its `HPointer` for kind 0. For a raw kind it must be a heap object holding a value
/// of that kind, and gives the value.
///
/// A raw element gives its own bits, with those above the code point cleared for a Char. For kind 0 that is not yet an
/// argument: the caller must box it, with `DirectCall::box`. If `slotKind` is another raw kind than the element's, this
/// aborts the process.
///
/// `i` must be less than `elems.size()`. The bits of an `HPointer` are not rooted, and are stale after a GC point.
uint64_t elemWordForSlot(const alloc::RootedElems& elems, size_t i, uint32_t slotKind) {
    const u8 k = elems.kind(i);
    const Unboxable u = elems.get(i);
    if (k == 0) return Elm::DirectCall::unbox(Export::encode(u.p), slotKind);
    if (slotKind != 0 && slotKind != k) canonicalKindDefect("a list element of one kind for a slot of another", "List.sortBy/sortWith");
    uint64_t bits;
    std::memcpy(&bits, &u, sizeof(bits));
    return k == 3 ? (bits & 0xFFFFFFFFull) : bits;
}

/// Returns what `kernelListMapN` returns for `closure`, the lists `xs` and `ys`, and `wantedKind`. A GC point.
HPtr listMap2(HPtr closure, HPtr xs, HPtr ys, int wantedKind) {
    HPointer lists[2] = {
        Export::decode(xs.toBits()),
        Export::decode(ys.toBits()),
    };
    HPointer closureHP = Export::decode(closure.toBits());
    HPointer result = kernelListMapN(2, lists, closureHP, wantedKind);
    return HPtr::fromBits(Export::encode(result));
}

/// Returns what `kernelListMapN` returns for `closure`, the lists `xs`, `ys` and `zs`, and `wantedKind`. A GC
/// point.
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

/// Returns what `kernelListMapN` returns for `closure`, the lists `ws`, `xs`, `ys` and `zs`, and `wantedKind`. A GC
/// point.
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

/// Returns what `kernelListMapN` returns for `closure`, the lists `vs`, `ws`, `xs`, `ys` and `zs`, and `wantedKind`. A
/// GC point.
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

HPtr Elm_Kernel_List_cons(HPtr head, HPtr tail) {
    uint64_t head_bits = head.toBits();
    uint64_t tail_bits = tail.toBits();
    Unboxable headVal;
    headVal.p = Export::decode(head_bits);
    HPointer result = List::cons(headVal, Export::decode(tail_bits), true);
    return HPtr::fromBits(Export::encode(result));
}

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

// The code point is the low 32 bits of `head_raw`. The upper bits are ignored.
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

    // `String.split`, whose result elm/core passes to this function, returns an array in JavaScript but a list here.
    assert((hdr->tag == Tag_Cons || hdr->tag == Tag_ConsChunk) && "List.fromArray: argument is not a list");
    (void)hdr;
    return array;
}

HPtr Elm_Kernel_List_toArray(HPtr list) {
    uint64_t list_bits = list.toBits();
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

    // Only a heap object that is not a list node, or the null word, reaches here.
    return HPtr::fromBits(Export::encode(alloc::allocArray(0)));
}

//===----------------------------------------------------------------------===//
// Functions that call a closure on the elements
//===----------------------------------------------------------------------===//


// The file comment says how the forms with a suffix differ from those without.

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
// Functions that call no closure: `reverse`, `append`, `concat`, `take` and `drop`.
//
// Each passes its arguments to the function of the same name in `ListOps`. The elements keep their slot kinds. A list
// that one of them builds may be made of chunk views, if `eco_g_list_chunks` is set.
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

    // Made before `saved` is taken, so that restoring to `saved` does not pop its root range.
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

    // The boxed keys. The vector has its final size from the start, so one root range covers it throughout. It is
    // filled with `[]`, which the collector skips.
    std::vector<HPointer> keys(n, alloc::listNil());
    rs.pushStackRootRange(keys.data(), n, /*hpointer_mask=*/~uint64_t(0));

    // The keys that are Ints, Floats or Chars, as raw words of kind `keyKind`. If `keyKind` is 0, the keys are in
    // `keys` instead.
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
                if (ak == 0 && elems.kind(i) != 0) args[0] = Elm::DirectCall::box(args[0], elems.kind(i));
                uint64_t k = dc.call(args);
                if (keyKind == 0) keys[i] = Export::decode(k);
                else rawKeys[i] = k;
            }
        }
    }
    if (!direct) {
        // A key is comparable, so it is not a function, and the key function lacks exactly one argument. Only then does
        // the `result_kind` in its header describe the key.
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

    // Raw keys are put in the order that `Utils::compare` gives their values.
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
        // A key may be an embedded constant, such as `""` or `[]`. It has no address, and `Utils::compare` takes null
        // for it.
        void* keyA = alloc::isConstant(keys[a]) ? nullptr
                                                : Allocator::resolveFast(keys[a]);
        void* keyB = alloc::isConstant(keys[b]) ? nullptr
                                                : Allocator::resolveFast(keys[b]);
        HPointer orderHP = Utils::compare(keyA, keyB);
        return eco_get_tag(HPtr::fromHPointer(orderHP)) == 0;  // LT
    });

    rs.restoreStackRangePoint(saved);

    HPointer result = listFromPermutation(indices, elems);
    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_List_sortWith(HPtr closure, HPtr list) {
    auto& allocator = Allocator::instance();

    // Made before `saved` is taken, as in `List.sortBy`.
    alloc::RootedElems elems;
    listToElems(Export::decode(list.toBits()), elems);
    if (elems.empty()) {
        return HPtr::fromBits(Export::encode(alloc::listNil()));
    }

    HPointer closureHP = Export::decode(closure.toBits());

    auto& rs = allocator.getRootSet();
    size_t saved = rs.stackRangePoint();
    rs.pushStackRootRange(&closureHP, 1, 1);
    // The boxes made for raw elements when the comparator takes its arguments boxed. They are roots because making the
    // second may move the first.
    HPointer boxedArgs[2] = { alloc::listNil(), alloc::listNil() };
    rs.pushStackRootRange(boxedArgs, 2, /*hpointer_mask=*/3);

    // `std::stable_sort` may hold what it sorts in a buffer of its own, which is not a root. The comparator is a GC
    // point, so an `HPointer` in that buffer would become stale. Indices do not.
    std::vector<size_t> indices(elems.size());
    std::iota(indices.begin(), indices.end(), 0);

    // The general path below also takes a comparator curried over two stages, which `DirectCall` does not. An Order is
    // boxed, but it is an embedded constant, so `eco_get_tag` reads its constructor from the word.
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
                // The elements are read only now, because the boxing above may have collected.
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
        return eco_get_tag(HPtr::fromBits(order)) == 0;  // LT means a < b
    });

    rs.restoreStackRangePoint(saved);

    HPointer result = listFromPermutation(indices, elems);
    return HPtr::fromBits(Export::encode(result));
}

} // extern "C"
