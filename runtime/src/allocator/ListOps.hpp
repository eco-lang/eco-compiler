// C++ code in the runtime and the kernels sometimes has to build, search, join, cut or sort an Elm `List`. To do that
// by hand it would have to know every form a list can take, and keep its references good while the garbage collector
// moves objects. The functions here do both. Most are modelled on those of Elm's `List` module, but some of these are
// narrower, as their comments say.
//
// A list is a chain of nodes that ends at `[]`, a constant with no object behind it. There are two kinds of node, and
// one list may mix them. A *list cell* (`Cons`) holds one element. A *chunk view* (`ConsChunk`) stands for a run of
// elements stored side by side in a separate object. `HeapHelpers.hpp` has the cursors that walk both. The functions
// here that return a list may use either form, except where a comment promises list cells. The form does not affect
// what the list contains.
//
// Each element has a *slot kind*, a number that says how to read its 64 bits: 0 for a *boxed* element, which is an
// `HPointer`, 1 for a raw Int, 2 for a raw Float and 3 for a raw Char. A function that copies elements into a new
// list keeps their kinds, apart from `sort`. A value that C++ code supplies with only a `bool` to say whether it is
// boxed, such as the result of a `map` callback, is taken to be an Int if it is not boxed. Such a value therefore
// cannot become a Float or Char element.
//
// `HeapHelpers.hpp` defines the terms *GC point*, *current* and *root*, and the rules for references that go with them.
// Here the rules mean three things:
//
// - Every boxed argument must be current. After a function that is a GC point returns, the caller's own copies of its
//   arguments are stale unless the caller rooted them, and the result is not rooted.
// - A callback may allocate. While one runs, all that the function still needs from the list, and the values it has
//   collected for a new list, are rooted.
// - A callback gets its arguments by value. If it needs a boxed one, a fold's accumulator included, after a GC point
//   of its own, it must root its copy. A boxed value that it returns must be current.
//
// An Elm list does not change once it is built, so a result may share nodes with an argument, or be an argument. The
// comments of `append`, `drop` and the others concerned say when.
//
// A function that allocates, or that takes a callback, uses the calling thread's heap and roots, so that thread must
// have a heap.

#ifndef ECO_LIST_OPS_H
#define ECO_LIST_OPS_H

#include "Allocator.hpp"
#include "HeapHelpers.hpp"
#include <vector>
#include <functional>

namespace Elm {
namespace ListOps {

// ============================================================================
// Construction
// ============================================================================

/// Returns the one-element list `[value]`, made of one list cell. `value` is boxed if `is_boxed` is true and otherwise
/// an Int. A GC point.
inline HPointer singleton(Unboxable value, bool is_boxed) {
    return alloc::cons(value, alloc::listNil(), is_boxed);
}

/// Returns the list of the Ints from `low` to `high`, both included, or `[]` if `low` is greater than `high`. The list
/// is made of list cells. A GC point unless it is `[]`.
///
/// `low` must be greater than the smallest `i64`. Otherwise the loop counter overflows, which is undefined behaviour.
inline HPointer range(i64 low, i64 high) {
    if (low > high) return alloc::listNil();

    HPointer result = alloc::listNil();
    for (i64 i = high; i >= low; --i) {
        result = alloc::cons(alloc::unboxedInt(i), result, false);
    }
    return result;
}

/// Returns a list of `n` copies of `value`, or `[]` if `n` is not positive. The list is made of list cells. `value` is
/// boxed if `is_boxed` is true and otherwise an Int. A GC point unless the list is `[]`.
inline HPointer repeat(i64 n, Unboxable value, bool is_boxed) {
    if (n <= 0) return alloc::listNil();

    HPointer result = alloc::listNil();
    auto& rs = Allocator::instance().getRootSet();
    size_t saved = rs.stackRangePoint();
    if (is_boxed) rs.pushStackRootRange(&value.p, 1, 1);
    for (i64 i = 0; i < n; ++i) {
        result = alloc::cons(value, result, is_boxed);
    }
    rs.restoreStackRangePoint(saved);
    return result;
}

// ============================================================================
// Access
// ============================================================================

/// Returns whether `list` is `[]`.
inline bool isEmpty(HPointer list) {
    return alloc::isNil(list);
}

/// Returns the number of elements in `list`. A chunk view records the length of the list from there on, so only the
/// list cells before the first view are walked. An object that is not a list node counts as the end. Never collects.
inline i64 length(HPointer list) {
    i64 count = 0;
    HPointer current = list;

    while (!alloc::isNil(current) && current.ptr_ind == 0) {
        void* node = Allocator::resolveFast(current);
        Header* hdr = getHeader(node);
        if (hdr->tag == Tag_ConsChunk) {
            // `len` is the length of the whole list from this view on, not of its run.
            count += static_cast<ConsChunk*>(node)->len;
            break;
        }
        if (hdr->tag != Tag_Cons) break;
        ++count;
        current = static_cast<Cons*>(node)->tail;
    }

    return count;
}

/// Returns `Just` the first element of `list`, with its slot kind, or `Nothing` if `list` is `[]`. A GC point unless
/// `list` is `[]`.
HPointer head(HPointer list);

/// Returns `Just` the list after the first element of `list`, or `Nothing` if `list` is `[]`. The tail is shared with
/// `list`, though it may start with a new chunk view. A GC point unless `list` is `[]`.
HPointer tail(HPointer list);

/// Returns `Just` the element at position `index` of `list`, counting from 0, with its slot kind. Returns `Nothing` if
/// `index` is negative or is not less than the length. The time taken grows with `index`. A GC point unless the result
/// is `Nothing`.
HPointer getAt(i64 index, HPointer list);

/// Returns `Just` the last element of `list`, with its slot kind, or `Nothing` if `list` is `[]`. Visits every element.
/// A GC point unless `list` is `[]`.
HPointer last(HPointer list);

// ============================================================================
// Transform
// ============================================================================

/// A function from an element, and whether it is boxed, to a new element. Nothing in this component takes one.
using Mapper = std::function<Unboxable(Unboxable, bool)>;
/// The callback of `map`: a function from an element, and whether it is boxed, to a new element, and whether that is
/// boxed. A new element that is not boxed is taken to be an Int. It may allocate, under the rules for callbacks in the
/// file comment.
using MapperWithBoxed = std::function<std::pair<Unboxable, bool>(Unboxable, bool)>;

/// Returns the list of what `mapper` returns for each element of `list`, in order. Each new element is boxed or an Int,
/// as `mapper` says; the bits of a raw Float or Char would be stored as an Int. `mapper` is called once per element,
/// from first to last. A GC point unless `list` is `[]`.
HPointer map(MapperWithBoxed mapper, HPointer list);

/// The callback of `indexedMap`: a `MapperWithBoxed` that is first given the element's position in the list, counting
/// from 0.
using IndexedMapper = std::function<std::pair<Unboxable, bool>(i64, Unboxable, bool)>;

/// Returns what `map` returns, but also passes `mapper` the position of each element. A GC point unless `list` is `[]`.
HPointer indexedMap(IndexedMapper mapper, HPointer list);

/// A test of an element, given with whether it is boxed. It may allocate, under the rules for callbacks in the file
/// comment.
using Predicate = std::function<bool(Unboxable, bool)>;

/// Returns a new list of the elements of `list` for which `pred` returns true, in order and with their slot kinds.
/// `pred` is called once per element, from first to last. A GC point unless `list` is `[]`.
HPointer filter(Predicate pred, HPointer list);

/// The callback of `filterMap`: a function from an element, and whether it is boxed, to a `Maybe`, which is `Nothing`
/// or a heap object for `Just` the value to keep. It may allocate, under the rules for callbacks in the file comment.
using FilterMapper = std::function<HPointer(Unboxable, bool)>;

/// Returns the list of the values that `mapper` wraps in `Just` for the elements of `list`, in order, each with the
/// slot kind it has in its `Just`. `mapper` is called once per element, from first to last. A GC point unless `list` is
/// `[]`.
///
/// A `Just` is recognised as a `Custom` object with constructor index 0. Any other result is dropped, which includes
/// every embedded constant.
HPointer filterMap(FilterMapper mapper, HPointer list);

// ============================================================================
// Combine
// ============================================================================

/// Returns the elements of `a` followed by those of `b`. The elements of `a` are copied, with their slot kinds, and `b`
/// is shared. Returns `b` itself if `a` is `[]`, and otherwise `a` itself if `b` is `[]`. A GC point unless one of them
/// is `[]`.
HPointer append(HPointer a, HPointer b);

/// Returns a new list of the elements of every list in `listOfLists`, in order and with their slot kinds. Every
/// element of `listOfLists` must be a list; nothing checks it. Unlike `append`, it copies the last list too. A GC
/// point unless the result is `[]`.
HPointer concat(HPointer listOfLists);

/// Returns a new list of the elements of `list`, with their slot kinds and with `sep` between each two neighbours.
/// `sep` is boxed if `sep_is_boxed` is true and otherwise an Int. If `list` has one element the result is `list`
/// itself, and if it has none the result is `[]`. A GC point in all other cases.
HPointer intersperse(Unboxable sep, bool sep_is_boxed, HPointer list);

/// Returns the list of the pairs `(a, b)` of the elements at the same position in `listA` and `listB`. It is as long as
/// the shorter list, and is made of list cells. The elements keep their slot kinds in the pairs. Despite the name, no
/// function is applied. A GC point unless one of the lists is `[]`.
HPointer map2(HPointer listA, HPointer listB);

/// Returns the list of the triples `(a, b, c)` of the elements at the same position in `listA`, `listB` and `listC`. It
/// is as long as the shortest list, and is made of list cells. The elements keep their slot kinds in the triples.
/// Despite the name, no function is applied. A GC point unless one of the lists is `[]`.
HPointer map3(HPointer listA, HPointer listB, HPointer listC);

// ============================================================================
// Sub-lists
// ============================================================================

/// Returns a new list of the first `n` elements of `list`, with their slot kinds, or of all of them if there are fewer
/// than `n`. Returns `[]` if `n` is not positive. A GC point unless the result is `[]`.
HPointer take(i64 n, HPointer list);

/// Returns `list` without its first `n` elements, or `[]` if it has no more than `n`. If `n` is not positive the result
/// is `list` itself.
///
/// A result other than `[]` shares its elements with `list`. It is one of the nodes of `list`, unless it has to start
/// inside the run of a chunk view. It then starts with a new view of the rest of that run, and only then is this a GC
/// point. The walk passes over a run in one step. If it meets an object that is not a list node, the result is `[]`.
HPointer drop(i64 n, HPointer list);

/// Returns the pair `(passing, failing)` of two new lists: the elements of `list` for which `pred` returns true, and
/// those for which it returns false. Both are in order, and the elements keep their slot kinds. `pred` is called once
/// per element, from first to last. A GC point.
HPointer partition(Predicate pred, HPointer list);

/// Returns the pair `(firsts, seconds)` of two new lists: the first fields of the pairs in `listOfPairs`, and the
/// second fields. Both are in order, and the fields keep their slot kinds. A GC point.
///
/// Every element must be a reference to a `Tuple2`. Nothing checks that, but an element that is an embedded constant is
/// skipped.
HPointer unzip(HPointer listOfPairs);

// ============================================================================
// Folds and aggregates
// ============================================================================

/// One step of a fold: a function from an element, whether it is boxed, and the accumulator, to the next accumulator.
/// It may allocate, under the rules for callbacks in the file comment.
using Folder = std::function<Unboxable(Unboxable, bool, Unboxable)>;

/// Returns the accumulator after `fold` has been applied to each element of `list`, from first to last, starting with
/// `acc`. For `[]` that is `acc`.
///
/// The accumulator is not rooted here, because its type does not say whether it is an `HPointer`. There is no GC point
/// between one call of `fold` and the next, so what `fold` returns reaches the next call, or the caller, unchanged. A
/// GC point if `fold` is one.
Unboxable foldl(Folder fold, Unboxable acc, HPointer list);

/// Returns the accumulator after `fold` has been applied to each element of `list`, from last to first, starting with
/// `acc`. For `[]` that is `acc`. The accumulator is treated as in `foldl`. A GC point if `fold` is one.
///
/// `fold` must not throw, because the roots this function pushes would then be left on the thread's root stack. The C++
/// memory it takes is in proportion to the number of nodes in `list`.
Unboxable foldr(Folder fold, Unboxable acc, HPointer list);

/// Returns the sum of the raw elements of `list`, each read as an Int, or 0 if there are none. Boxed elements are
/// skipped. It is meant for a list of Ints: the bits of a Float or Char are added as if they were an Int. The running
/// total must stay within an `i64`, because overflow is undefined behaviour here. Never collects.
inline i64 sum(HPointer list) {
    i64 total = 0;
    for (alloc::ListCursor c(list); !c.done(); c.next()) {
        if (c.currentKind() != 0) total += c.current().i;
    }
    return total;
}

/// Returns the product of the raw elements of `list`, each read as an Int, or 1 if there are none. Which elements
/// count, and the limit on the running total, are as for `sum`. Never collects.
inline i64 product(HPointer list) {
    i64 total = 1;
    for (alloc::ListCursor c(list); !c.done(); c.next()) {
        if (c.currentKind() != 0) total *= c.current().i;
    }
    return total;
}

/// Returns `Just` the largest element of `list`, with its slot kind, or `Nothing` if `list` is `[]`. A GC point unless
/// `list` is `[]`.
///
/// Elements are compared by their 64 bits as signed integers, which is the order of Ints. It is not Elm's order for
/// Floats or for boxed elements.
HPointer maximum(HPointer list);

/// Returns `Just` the smallest element of `list`, with its slot kind, or `Nothing` if `list` is `[]`. Elements are
/// compared as in `maximum`. A GC point unless `list` is `[]`.
HPointer minimum(HPointer list);

// ============================================================================
// Membership
// ============================================================================

/// Returns whether `pred` returns true for every element of `list`, which is so for `[]`. Calls `pred` from the first
/// element on, and stops when it returns false. A GC point if `pred` is one.
inline bool all(Predicate pred, HPointer list) {
    alloc::RootedListCursor cursor(list);
    Unboxable head;
    u8 kind;
    while (cursor.read(head, kind)) {
        bool ok;
        {
            HPointer* head_root = (kind == 0) ? &head.p : nullptr;
            Elm::StackRootGuard iter_guard({head_root});
            ok = pred(head, kind == 0);
        }
        if (!ok) return false;
        cursor.advance();
    }
    return true;
}

/// Returns whether `pred` returns true for at least one element of `list`, which is not so for `[]`. Calls `pred` from
/// the first element on, and stops when it returns true. A GC point if `pred` is one.
inline bool any(Predicate pred, HPointer list) {
    alloc::RootedListCursor cursor(list);
    Unboxable head;
    u8 kind;
    while (cursor.read(head, kind)) {
        bool hit;
        {
            HPointer* head_root = (kind == 0) ? &head.p : nullptr;
            Elm::StackRootGuard iter_guard({head_root});
            hit = pred(head, kind == 0);
        }
        if (hit) return true;
        cursor.advance();
    }
    return false;
}



// ============================================================================
// Reversal and sorting
// ============================================================================

/// Returns the elements of `list` in reverse order, with their slot kinds, or `list` itself if it has fewer than two. A
/// GC point unless it returns `list` itself.
HPointer reverse(HPointer list);

/// Returns a new list of the elements of `list` in ascending order. It is only for a list of Ints: the 64 bits of every
/// element, whatever its slot kind, are read as an Int and stored as one. A GC point unless `list` is `[]`.
HPointer sort(HPointer list);

/// The callback of `sortBy`: a function from an element, and whether it is boxed, to the Int that the element is sorted
/// by. It may allocate, under the rules for callbacks in the file comment. It must return the same key each time it is
/// given the same element.
using KeyExtractor = std::function<i64(Unboxable, bool)>;

/// Returns a new list of the elements of `list`, with their slot kinds, in ascending order of the keys that `keyFn`
/// returns. The sort is not stable: elements with equal keys may change order. `keyFn` is called twice for each
/// comparison, not once per element. A GC point unless `list` is `[]`.
HPointer sortBy(KeyExtractor keyFn, HPointer list);

/// The callback of `sortWith`: a function from two elements, each followed by whether it is boxed, to a negative number
/// if the first sorts before the second, to zero if they are equal, and otherwise to a positive number. It may
/// allocate, under the rules for callbacks in the file comment.
///
/// "Sorts before" must be a strict weak ordering, and the answer for two elements must be the same each time.
using Comparator = std::function<int(Unboxable, bool, Unboxable, bool)>;

/// Returns a new list of the elements of `list`, with their slot kinds, in the order that `cmp` defines. The sort is
/// not stable: elements that `cmp` finds equal may change order. A GC point unless `list` is `[]`.
HPointer sortWith(Comparator cmp, HPointer list);

// ============================================================================
// Conversion to C++ vectors
// ============================================================================

/// Returns the elements of `list`, from first to last, each with its slot kind. The number is the kind itself, so 0
/// means boxed. `alloc::listFromUnboxables` builds a list from such a vector.
///
/// Never collects. The boxed values in the vector are not rooted, so they are stale after the next GC point.
inline std::vector<std::pair<Unboxable, u8>> toVector(HPointer list) {
    std::vector<std::pair<Unboxable, u8>> result;
    for (alloc::ListCursor c(list); !c.done(); c.next()) {
        result.emplace_back(c.current(), c.currentKind());
    }
    return result;
}

/// Returns the 64 bits of each element of `list` as an Int, from first to last, whatever its slot kind. It is meant for
/// a list of Ints. `alloc::listFromInts` builds a list from such a vector. Never collects.
inline std::vector<i64> toIntVector(HPointer list) {
    std::vector<i64> result;
    for (alloc::ListCursor c(list); !c.done(); c.next()) {
        result.push_back(c.current().i);
    }
    return result;
}

} // namespace ListOps
} // namespace Elm

#endif // ECO_LIST_OPS_H
