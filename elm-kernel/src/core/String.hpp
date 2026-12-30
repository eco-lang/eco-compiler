// This component implements, as C++ functions over String objects on the runtime heap, most of the kernel functions
// on which the `String` module of elm/core is built.
//
// Most of the work is done elsewhere. A String on the heap can take several forms, such as a UTF-16 leaf, a UTF-8
// form, whose bytes are all ASCII, a slice of another String, or a rope that joins two. `Elm::StringOps`
// (`allocator/StringOps.hpp`) describes the forms and implements most String operations over all of them. Most
// functions here only pass their arguments to the function of the same name there, whose comment gives the details,
// such as the form of the result. Four have code of their own: `fromList`, `lines`, `words` and `fromNumber`.
//
// Two units of measure are in use. A length or a position in a String is counted in UTF-16 units. A Char is one code
// point, which takes one unit, or two (a surrogate pair) if it is above 0xFFFF. An operation that reads Chars from a
// String takes a valid surrogate pair as one Char, and a surrogate that is not part of one as a Char of its own.
//
// A String is passed in as a `void*`: the address of its object, or null for the Empty constant, which is the empty
// String. The collector may move the object, so the rules of `allocator/HeapHelpers.hpp` apply. In its terms:
//
// - A *GC point* is a call that may run a collection. A function here is one if its comment says so.
// - An address or an `HPointer` that is passed in must be good when the call is made. A GC point keeps its own operands
//   alive for as long as it needs them, so the caller need not root them for its sake. But afterwards the caller's
//   address is stale, and so is any `HPointer` that the caller has not rooted.
// - An `HPointer` that is returned is not rooted.
//
// A String can have at most 2^32 - 1 units, and what `allocator/StringOps.hpp` says about longer ones applies here.
//
// The wrappers with C linkage are in `StringExports.cpp`, and `KernelExports.h` declares them. The operations that
// take an Elm function are implemented there: `map`, `filter`, `any` and `all` here take a C++ function pointer and
// cannot apply an Elm closure, and there is no `foldl` or `foldr` here.
#ifndef ECO_STRING_HPP
#define ECO_STRING_HPP

#include "allocator/Heap.hpp"
#include "allocator/HeapHelpers.hpp"

namespace Elm::Kernel::String {

// ============================================================================
// Length
// ============================================================================

/// Returns the length of `str` in UTF-16 units, which is 0 for null.
i64 length(void* str);

// ============================================================================
// Concatenation
// ============================================================================

/// Returns `a` followed by `b`, in the form that `StringOps::append` gives. A GC point.
HPointer append(void* a, void* b);

/// Returns the Strings of the Elm list `stringList` joined in order, with `sep` between each element and the next, in
/// the form that `StringOps::join` gives. A GC point.
HPointer join(void* sep, HPointer stringList);

// ============================================================================
// Character Operations
// ============================================================================

/// Returns the Char `c` followed by `str`. A code point above 0xFFFF is written as a surrogate pair. A GC point.
HPointer cons(u32 c, void* str);

/// Returns `Just ( c, rest )`, where `c` is the first Char of `str` and `rest` is the String of what follows it, or
/// `Nothing` if `str` is null or empty. A GC point.
HPointer uncons(void* str);

/// Returns the String of the Chars in the Elm list `chars`, in order, or the Empty constant if the list is empty.
///
/// An element may hold its Char raw or refer to a boxed `ElmChar`. Each Char is written as one or two units, as
/// `StringOps::encodeCodePoint` does. The result is a UTF-8 form if every Char is below 0x80 and UTF-8 Strings are
/// enabled, and otherwise a UTF-16 String. A GC point.
HPointer fromList(HPointer chars);

// ============================================================================
// Higher-Order Operations
// ============================================================================

/// A function from the code point of a Char to the code point that replaces it. `map` calls it once for each Char, in
/// order, while it reads only a copy of the String, so it may run a GC point.
using CharMapper = u32 (*)(u32);

/// A test of one Char, given as a code point.
///
/// It must not run a GC point, because the functions here do not root the String while they call it. `any` and `all`
/// stop at the first Char that decides the result. `filter` may call it twice for one Char, and it must give the same
/// answer both times. Nothing checks either rule.
using CharPredicate = bool (*)(u32);

/// Returns the String of what `func` gives for each Char of `str`, in order. It is a UTF-16 String even if it is all
/// ASCII, or the Empty constant if `str` is null or empty. A GC point.
HPointer map(CharMapper func, void* str);

/// Returns the Chars of `str` for which `pred` is true, in order, in the form that `StringOps::filter` gives. A GC
/// point.
HPointer filter(CharPredicate pred, void* str);

/// Returns whether `pred` is true for some Char of `str`, which it is not if `str` is null or empty.
bool any(CharPredicate pred, void* str);

/// Returns whether `pred` is true for every Char of `str`, which it is if `str` is null or empty.
bool all(CharPredicate pred, void* str);

// ============================================================================
// Slicing
// ============================================================================

/// Returns the units of `str` from index `start` up to but not including `end`, in the form that `StringOps::slice`
/// gives. A negative index counts from the end, and an index outside the String is then moved to its nearer end. If
/// `start` is then not before `end`, or `str` is null, the result is the Empty constant. A GC point.
HPointer slice(i64 start, i64 end, void* str);

// ============================================================================
// Splitting
// ============================================================================

/// Returns the Elm list of the pieces of `str` between the occurrences of `sep`, which are found from the left and do
/// not overlap.
///
/// A null or empty `str` gives a list that holds only the empty String. For any other `str`, a null or empty `sep`
/// gives each Char of `str` as a String of its own. `StringOps::split` says when a piece shares units instead of
/// copying them. A GC point.
HPointer split(void* sep, void* str);

/// Returns the Elm list of the lines of `str`, which end at each `"\r\n"`, and at each `"\r"` or `"\n"` that is not
/// part of one. The line ends are left out.
///
/// The text after the last line end is a line too, even if it is empty. So a null or empty `str` gives a list that
/// holds only the empty String.
///
/// If `str` is a UTF-8 form and UTF-8 Strings are enabled, each line is what `slice` gives for its range, so a long one
/// shares the bytes of `str`. Otherwise each line that is not empty is a new UTF-16 String. A GC point.
HPointer lines(void* str);

/// Returns the Elm list of the words of `str`: the runs of units that are not white space, as
/// `StringOps::isJsWhitespace` defines it. If there are none, or `str` is null, the list holds only the empty String.
///
/// The words are cut from what `trim` gives for `str`. If that is a UTF-8 form and UTF-8 Strings are enabled, each word
/// is what `slice` gives for its range, so a long one shares the bytes. Otherwise each is a new UTF-16 String. A GC
/// point.
HPointer words(void* str);

// ============================================================================
// Transformation
// ============================================================================

/// Returns the Chars of `str` in reverse order. The two units of a valid surrogate pair stay in order. A GC point.
HPointer reverse(void* str);

/// Returns `str` in upper case, by Unicode's simple case mapping. That maps each code point to one code point,
/// whatever is around it and whatever the locale. The length in units does not change. A GC point.
HPointer toUpper(void* str);

/// Returns `str` in lower case, by the same kind of mapping as `toUpper`. A GC point.
HPointer toLower(void* str);

/// Returns `str` without the white space at its start and end. White space is what `StringOps::isJsWhitespace` accepts.
/// A GC point.
HPointer trim(void* str);

/// Returns `str` without the white space at its start, which is defined as for `trim`. A GC point.
HPointer trimLeft(void* str);

/// Returns `str` without the white space at its end, which is defined as for `trim`. A GC point.
HPointer trimRight(void* str);

// ============================================================================
// Searching
// ============================================================================

/// Returns whether `str` begins with `prefix`. Every String begins with a null or empty `prefix`.
///
/// A GC point, because the search may make a flat copy of a rope, as `StringOps::startsWith` describes.
bool startsWith(void* prefix, void* str);

/// Returns whether `str` ends with `suffix`. Every String ends with a null or empty `suffix`. A GC point, as
/// `startsWith` is.
bool endsWith(void* suffix, void* str);

/// Returns whether `needle` occurs in `haystack`. A null or empty `needle` occurs in every String. Unlike `startsWith`
/// and `endsWith`, this is not a GC point.
bool contains(void* needle, void* haystack);

/// Returns the Elm list of the unit indexes at which `needle` occurs in `haystack`, in increasing order. The
/// occurrences do not overlap: the search goes on after the end of each match, so `"aa"` occurs in `"aaaa"` at 0 and
/// 2.
///
/// A null or empty `needle`, or a null `haystack`, gives the empty list. A GC point.
HPointer indexes(void* needle, void* haystack);

// ============================================================================
// Conversion
// ============================================================================

/// Returns `Just` the Int that `str` spells in decimal, or `Nothing`. `StringOps::toInt` says which texts are
/// accepted. A GC point.
HPointer toInt(void* str);

/// Returns `Just` the Float that `str` spells, or `Nothing`. `StringOps::toFloat` says which texts are accepted. A GC
/// point.
HPointer toFloat(void* str);

/// Returns the text of the number `n`, as `StringOps::fromInt` or `StringOps::fromFloat` writes it.
///
/// `n` is the address of a boxed number, an `ElmInt` or an `ElmFloat`. If it is null, or its object has any other tag,
/// the result is the Empty constant. A GC point.
HPointer fromNumber(void* n);

} // namespace Elm::Kernel::String

#endif // ECO_STRING_HPP
