#ifndef ECO_UTILS_HPP
#define ECO_UTILS_HPP

// Elm's `==`, `compare` and `++` work on values of many types, and one value can be stored in more than one form. This
// component is the native runtime's version of the three, which decides them by what a value means and not by how it is
// laid out. The JVM runtime and the generated JavaScript have versions of their own.
//
// It holds structural equality (`equal`, `notEqual`, and `unwrapHashedViews`, a step before them), ordering (`compare`,
// `cmp3`, `lt`, `le`, `gt`, `ge`, `compareFloat`), `append`, and the words of the three Order values. The `extern "C"`
// functions that compiled code calls are declared in `KernelExports.h`. They wrap these, and add variants that take
// Int, Float and Char raw.
//
// Three facts about the heap shape everything here.
//
// First, one value can have several heap forms. A String may have any form `alloc::isString` accepts, and a Bytes value
// any form `alloc::byteBufferView` reads. A non-empty list is a *spine* of nodes, each a `Tag_Cons` cell or a
// `Tag_ConsChunk` view of several elements. Two Dicts or SeqDicts with the same entries can differ inside. And a slot,
// which is a field or an element, has a 2-bit *kind* that says how it holds its value: 0 for a heap word, and 1, 2 or 3
// for a raw Int, Float or Char. A primitive is normally held raw, but one behind a heap word, *boxed*, is accepted too,
// and is compared with a raw one of the same type by value.
//
// Second, a value may be an embedded constant, a word with no object behind it. `()`, `[]`, `""`, True, False, LT, EQ,
// GT and other constructors without fields are such words. The functions that take a `void*` get the address of an
// object, and a null pointer stands for any constant, so they cannot tell two constants apart. Nor can they see the
// constructor index or the view bit that a heap word may carry beside the address (`WORD_TAG_MASK` and `VIEW_BIT` in
// `Heap.hpp`). To decide an equality, a caller that holds words must therefore first settle on the words the cases
// where a side is a constant, or where either word has such bits. Words nested inside an object are handled here.
//
// Third, `""` is the Empty constant, and no String object of length 0 should exist. If one does, it is equal to `""`.
//
// A function here that takes an object's address, or a word, must be called on the eco thread, the one thread that runs
// Elm code, and the object must not have moved since the address or word was obtained. Of these functions only `append`
// can run a collection.

#include "allocator/Heap.hpp"
#include "allocator/HeapHelpers.hpp"

namespace Elm::Kernel::Utils {

// ============================================================================
// Order Constants
// ============================================================================

/// Does nothing. The Order values are embedded constants, which need no allocation and no GC roots. The function is
/// there for the export with which a host registers those roots.
void initOrderSingletons();

/// Returns the word of the Order value LT, an embedded constant, which never goes stale.
uint64_t getOrderLT();
/// Returns the word of the Order value EQ, an embedded constant, which never goes stale.
uint64_t getOrderEQ();
/// Returns the word of the Order value GT, an embedded constant, which never goes stale.
uint64_t getOrderGT();

// ============================================================================
// Comparison Operations
// ============================================================================

/// Prepares two words for `==` when either is a view, the form of a `Hash.Hashed` in which a bit of the word marks it
/// (`VIEW_BIT` in `Heap.hpp`). `equal` cannot see that bit.
///
/// If neither word is a view, does nothing and returns true. Otherwise both must be current words of `Hash.Hashed`
/// values, each a view or an `ElmHashed` object. Returns false if their stored hashes differ, or if one is an
/// `ElmHashed` that holds a raw Int, Float or Char, since a view never stands for one. The caller must then take the
/// two as unequal, and must not use `a` and `b`, which may have been changed. Otherwise returns true, with `a` and `b`
/// replaced by the words of the two values, which the caller must still compare. Such a word can be a constant or carry
/// a constructor index.
///
/// Computes and stores the hash of a view whose hash slot is empty. Allocates nothing on the Elm heap.
bool unwrapHashedViews(uint64_t& a, uint64_t& b);

/// Returns the Order value LT, EQ or GT for the sign of `cmp3(a, b)`, which has the same requirements.
///
/// The result is an embedded constant, so it never goes stale. Allocates nothing on the Elm heap.
HPointer compare(void* a, void* b);

/// Returns a negative number, zero or a positive number as `a` orders below, equal to or above `b`.
///
/// Only the sign means anything: the number may be a difference of code units, lengths or heap tags, or what `memcmp`
/// returned.
///
/// Ints order numerically, Floats by `compareFloat`, Chars by code point, and Strings by `StringOps::compare`, in any
/// form. Tuples compare slot by slot, and lists element by element, in any mixture of spine nodes. A list orders below
/// a longer one that it begins. A boxed list element or tuple slot orders against a raw one of the same type by value.
///
/// Two nulls give 0, and a null orders below any object except a String of length 0, which it equals. So `""` and `[]`
/// come out as the least of their types, but two different constants come out equal.
///
/// Both values must be of one comparable type, which is not checked in general. Tuples and lists of other types must
/// not be passed: comparing two of their slots can fail an assertion, as it does for different constants such as True
/// and False, and without assertions the behaviour is then undefined. For other values of the wrong type the result
/// means little: objects with different heap tags order by tag, apart from two Strings or two list nodes, and two
/// objects with the same tag but of no type above, such as two Customs, give 0.
///
/// `a` and `b` must each be null or an address that `Allocator::wrap` accepts. Allocates nothing on the Elm heap.
int cmp3(void* a, void* b);

/// Returns -1, 0 or 1 as `a` is below, equal to or above `b` in a total order, in which NaN equals NaN and is above
/// every number, and -0 equals +0.
///
/// `compare` and `cmp3` order Floats by it, those inside tuples and lists included. `lt`, `le`, `gt` and `ge` do so
/// only for Floats inside tuples and lists.
inline int compareFloat(double a, double b) {
    if (a < b) return -1;
    if (a > b) return 1;
    if (a == b) return 0;
    const bool aNaN = a != a;
    const bool bNaN = b != b;
    return aNaN == bNaN ? 0 : (aNaN ? 1 : -1);
}

// ============================================================================
// Equality Operations
// ============================================================================

/// Returns whether `a` and `b` are equal Elm values.
///
/// An object is equal to itself, even if it is or holds a NaN. So are two nulls, although they may stand for different
/// constants. A null and an object are equal only if the object is a String of length 0. Two different objects are
/// compared by type:
///   - Ints and Chars by value, and Floats by IEEE `==`, so NaN is unequal and -0 equals +0.
///   - Strings and Bytes by content, in any form.
///   - Lists element by element, in any mixture of spine nodes.
///   - Tuples slot by slot, and records and arrays likewise if they have the same number of slots.
///   - Values of custom types slot by slot, if the constructor and the number of fields agree, apart from those in the
///     next two items.
///   - Dicts by their entries in key order, and SeqDicts by their entries in insertion order, whatever they look like
///     inside.
///   - Json.Values that are `Custom` objects as JSON, by `json::equal`. An Int equals a Float of the same value there.
///   - `ElmHashed` objects by their stored hashes and then, if those agree, by the values.
///   - Tensors by element type, dimensions and elements. Float elements compare by IEEE `==`, others by their bytes.
///
/// Two different function objects are unequal, and so are objects of any type not listed. Objects with different heap
/// tags are unequal, apart from the forms of one String, Bytes or list. Slots are compared by the same rules, but two
/// slots that hold heap words are decided on the words first. If either word is a `Hash.Hashed` view, the two are
/// compared by their stored hashes and then by the values, even if the other is an `ElmHashed`. Otherwise different
/// constants are unequal there, as are words with different constructor indexes. A boxed primitive in a slot is
/// compared with a raw one of the same type by value.
///
/// To keep deep values from exhausting the C stack, a pair of objects below 100 levels of boxed slots is normally put
/// aside and compared later, from level 0. The length of a list adds no levels.
///
/// `a` and `b` must each be null or an address that `Allocator::wrap` accepts. Allocates nothing on the Elm heap, so it
/// cannot collect, but it uses C++ memory for deep values, Dicts, SeqDicts and Json.Values. It may fill the empty hash
/// slots of `Hash.Hashed` views that it meets.
bool equal(void* a, void* b);

/// Returns `!equal(a, b)`, with the requirements of `equal`.
bool notEqual(void* a, void* b);

/// Returns whether `a` is below `b`: IEEE `<` for two Float objects, which is false if either is NaN, and
/// `cmp3(a, b) < 0` for anything else. The requirements are those of `cmp3`.
bool lt(void* a, void* b);

/// Returns whether `a` is below or equal to `b`: IEEE `<=` for two Float objects, which is false if either is NaN, and
/// `cmp3(a, b) <= 0` for anything else. The requirements are those of `cmp3`.
bool le(void* a, void* b);

/// Returns whether `a` is above `b`: IEEE `>` for two Float objects, which is false if either is NaN, and
/// `cmp3(a, b) > 0` for anything else. The requirements are those of `cmp3`.
bool gt(void* a, void* b);

/// Returns whether `a` is above or equal to `b`: IEEE `>=` for two Float objects, which is false if either is NaN, and
/// `cmp3(a, b) >= 0` for anything else. The requirements are those of `cmp3`.
bool ge(void* a, void* b);

// ============================================================================
// Append Operation
// ============================================================================

/// Returns `a ++ b` for two Strings or two lists.
///
/// A null stands for the empty value, and the other argument is then returned itself. The two must not both be null
/// (asserted), because there is then no object to return. Otherwise Strings are joined by `StringOps::append` and lists
/// by `ListOps::append`.
///
/// Both must be of one type, which is not checked. If `a` is neither a String nor a list, or is a String and `b` is
/// not, `a` itself is returned.
///
/// A GC point unless an operand is empty, so afterwards `a` and `b` may be stale. The result is not rooted, and is
/// stale after the next GC point.
HPointer append(void* a, void* b);

} // namespace Elm::Kernel::Utils

#endif // ECO_UTILS_HPP
