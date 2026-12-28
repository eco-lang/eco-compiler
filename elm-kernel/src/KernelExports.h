//===- KernelExports.h - C-linkage entry points of the Elm kernels --------===//
//
// Declares the C++ functions that the compiler's native code calls for Elm's kernel functions, for the kernel modules
// of elm/core, elm/virtual-dom, elm/browser, elm/json, elm/time, elm/url, elm/http, elm/bytes, elm/file, elm/parser
// and elm/regex.
//
// Native code calls a kernel by symbol name, so each entry point has C linkage and one fixed name and signature. The
// JavaScript and JVM outputs do not call these functions: they have kernels of their own. The definitions are in each
// module's `*Exports.cpp`.
//
// Names. The kernel function `Module.fn` is the symbol Elm_Kernel_ followed by `Module_fn`. The header also declares
// a few functions that are not Elm kernel functions: helpers named `elm_*` and `eco_*`, the three Order getters, an
// initialisation hook, and the `eco_register_*` functions that register effect managers.
//
// Values. An Int is usually an `int64_t`, and a Float a `double`. A Char is a Unicode code point. It is received as a
// `uint64_t`, of which only the low 32 bits are used: native code passes a Char as a 32-bit argument, which leaves
// the upper half of the register unspecified. It is returned as a `uint32_t`. Every other value is an `HPtr`, the
// 64-bit word `Heap.hpp` defines: a pointer to a heap object, or an embedded constant such as True, False, `()`,
// `[]`, `""`, Nothing, LT, EQ and GT. So a Bool is never a C `bool`, and a function that takes or returns one uses
// the True or False word. Some Ints have another C type: `Bitwise.shiftRightZfBy` returns one as a `uint64_t`,
// `Bytes.width` returns a raw one in an `HPtr`, and some JsArray functions take a boxed one.
//
// Boxed and raw. An Int, Float or Char is raw when it is passed or stored as itself, and boxed when an `HPtr` points
// to a heap object holding it. A parameter whose Elm type is a type variable is an `HPtr`, so a primitive passed
// through it is boxed. A program aborts when it makes such a box, unless it was built to allow boxes; ecoc and the
// test binaries allow them. The variants below exist so that no box is needed.
//
// Variants. A suffix `_Int`, `_Float` or `_Char` marks a variant of the unsuffixed function that takes, returns or
// stores a primitive of that type raw. Which value the suffix describes depends on the function: an argument, the
// elements of the array or list it builds, or its result. In the JsArray functions that take a size, a count or an
// index, a first `_Int` can instead mean that those numbers are raw, and a second suffix then gives the element type.
// The generated code selects the variant from the types at the call.
//
// Calling. Call these functions on the eco thread, which must have a heap. Treat every one as able to run a garbage
// collection, unless its comment says that it allocates nothing: a C++ caller must root the heap values it still
// needs. A closure argument is the `HPtr` of a Closure. Arguments are not checked against their Elm types.
//
// Functions with no native counterpart. Most Browser, Debugger and File functions need a browser. The Browser
// functions that look up an element by id return a Task that fails with `NotFound`, and a few functions return their
// argument unchanged. The rest end the process: they write "<Elm function> is not supported natively" and a newline to
// the calling thread's print destination and exit with status 1. The comments below say "ends the process with" and
// give that text.
//
//===----------------------------------------------------------------------===//

#ifndef ELM_KERNEL_EXPORTS_H
#define ELM_KERNEL_EXPORTS_H

#include <cstdint>
#include "../../runtime/src/allocator/Heap.hpp"
using Elm::HPtr;

namespace Elm {
/// The exception a failing Bytes decoder throws, from a read outside the bytes, a String that is not valid UTF-8, or
/// `Bytes.Decode.fail`. It carries nothing. Among the kernels only `Bytes.decode` below recovers from it, by
/// returning Nothing.
struct BytesDecodeFailure {};
}  // namespace Elm

extern "C" {

//===----------------------------------------------------------------------===//
// Basics Module (elm/core)
//===----------------------------------------------------------------------===//

/// Returns the arc cosine of `x` in radians, or NaN when `x` is outside -1 to 1.
double Elm_Kernel_Basics_acos(double x);
/// Returns the arc sine of `x` in radians, or NaN when `x` is outside -1 to 1.
double Elm_Kernel_Basics_asin(double x);
/// Returns the arc tangent of `x` in radians, between -pi/2 and pi/2.
double Elm_Kernel_Basics_atan(double x);
/// Returns the angle in radians, from -pi to pi, between the positive x axis and the point (`x`, `y`). `y` comes
/// first.
double Elm_Kernel_Basics_atan2(double y, double x);
/// Returns the cosine of `x`, an angle in radians.
double Elm_Kernel_Basics_cos(double x);
/// Returns the sine of `x`, an angle in radians.
double Elm_Kernel_Basics_sin(double x);
/// Returns the tangent of `x`, an angle in radians.
double Elm_Kernel_Basics_tan(double x);
/// Returns the square root of `x`, or NaN when `x` is negative.
double Elm_Kernel_Basics_sqrt(double x);
/// Returns the natural logarithm of `x`: minus infinity for 0, and NaN when `x` is negative.
double Elm_Kernel_Basics_log(double x);
/// Returns `a + b`, wrapped modulo 2^64.
int64_t Elm_Kernel_Basics_add_Int  (int64_t a, int64_t b);
/// Returns `a + b`, as IEEE 754 defines it.
double  Elm_Kernel_Basics_add_Float(double  a, double  b);
/// Returns `a - b`, wrapped modulo 2^64.
int64_t Elm_Kernel_Basics_sub_Int  (int64_t a, int64_t b);
/// Returns `a - b`, as IEEE 754 defines it.
double  Elm_Kernel_Basics_sub_Float(double  a, double  b);
/// Returns `a * b`, wrapped modulo 2^64.
int64_t Elm_Kernel_Basics_mul_Int  (int64_t a, int64_t b);
/// Returns `a * b`, as IEEE 754 defines it.
double  Elm_Kernel_Basics_mul_Float(double  a, double  b);
/// Returns `base` raised to the power `exp`, wrapped modulo 2^64. A negative `exp` gives 0, except that base 1 gives
/// 1, and base -1 gives 1 or -1 as `exp` is even or odd.
int64_t Elm_Kernel_Basics_pow_Int  (int64_t base, int64_t exp);
/// Returns `base` raised to the power `exp`, as `std::pow` does.
double  Elm_Kernel_Basics_pow_Float(double  base, double  exp);

/// Returns the boxed sum of two boxed numbers. `a` and `b` must point to heap objects and hold the same type of
/// number. Only `a` is inspected: both are read as Ints if it is an Int, and as Floats otherwise.
HPtr Elm_Kernel_Basics_add(HPtr a, HPtr b);
/// Returns the boxed difference `a - b` of two boxed numbers. The arguments are read as the boxed `Basics.add` above
/// reads them.
HPtr Elm_Kernel_Basics_sub(HPtr a, HPtr b);
/// Returns the boxed product of two boxed numbers. The arguments are read as the boxed `Basics.add` above reads them.
HPtr Elm_Kernel_Basics_mul(HPtr a, HPtr b);
/// Returns the boxed value of `a` raised to the power `b`, both boxed numbers. The arguments are read as the boxed
/// `Basics.add` above reads them.
HPtr Elm_Kernel_Basics_pow(HPtr a, HPtr b);
/// Returns the constant e, the base of natural logarithms.
double Elm_Kernel_Basics_e();
/// Returns the constant pi.
double Elm_Kernel_Basics_pi();
/// Returns `a / b` as IEEE 754 defines it: dividing by zero gives an infinity or NaN.
double Elm_Kernel_Basics_fdiv(double a, double b);
/// Returns `a // b`, truncated toward zero. Division by 0 gives 0, and division by -1 wraps.
int64_t Elm_Kernel_Basics_idiv(int64_t a, int64_t b);
/// Returns `x` modulo `modulus`, with the sign of `modulus`. A `modulus` of 0 gives 0.
int64_t Elm_Kernel_Basics_modBy(int64_t modulus, int64_t x);
/// Returns the remainder of `x` divided by `divisor`, with the sign of `x`. A `divisor` of 0 gives 0.
int64_t Elm_Kernel_Basics_remainderBy(int64_t divisor, int64_t x);
/// Returns the smallest Int not below `x`. A value outside the Int range gives the nearest Int, and NaN gives 0.
int64_t Elm_Kernel_Basics_ceiling(double x);
/// Returns the largest Int not above `x`. A value outside the Int range gives the nearest Int, and NaN gives 0.
int64_t Elm_Kernel_Basics_floor(double x);
/// Returns the Int nearest to `x`, with ties rounded toward positive infinity. A value outside the Int range gives
/// the nearest Int, and NaN gives 0.
int64_t Elm_Kernel_Basics_round(double x);
/// Returns `x` with its fraction removed. A value outside the Int range gives the nearest Int, and NaN gives 0.
int64_t Elm_Kernel_Basics_truncate(double x);
/// Returns the Float nearest to `x`. It is exact when the magnitude of `x` is at most 2^53.
double Elm_Kernel_Basics_toFloat(int64_t x);
/// Returns True when `x` is positive or negative infinity, and False otherwise.
HPtr Elm_Kernel_Basics_isInfinite(double x);
/// Returns True when `x` is NaN, and False otherwise.
HPtr Elm_Kernel_Basics_isNaN(double x);
/// Returns True when both Bools are True. Both arguments are already evaluated: nothing is short-circuited here.
HPtr Elm_Kernel_Basics_and(HPtr a, HPtr b);
/// Returns True when either Bool is True. Both arguments are already evaluated: nothing is short-circuited here.
HPtr Elm_Kernel_Basics_or(HPtr a, HPtr b);
/// Returns True when exactly one of the two Bools is True.
HPtr Elm_Kernel_Basics_xor(HPtr a, HPtr b);
/// Returns False for True and True for False.
HPtr Elm_Kernel_Basics_not(HPtr a);

//===----------------------------------------------------------------------===//
// Bitwise Module (elm/core)
//===----------------------------------------------------------------------===//

/// Returns the bitwise AND of two 64-bit Ints.
int64_t Elm_Kernel_Bitwise_and(int64_t a, int64_t b);
/// Returns the bitwise OR of two 64-bit Ints.
int64_t Elm_Kernel_Bitwise_or(int64_t a, int64_t b);
/// Returns the bitwise exclusive OR of two 64-bit Ints.
int64_t Elm_Kernel_Bitwise_xor(int64_t a, int64_t b);
/// Returns `a` with all 64 bits inverted.
int64_t Elm_Kernel_Bitwise_complement(int64_t a);
/// Returns `a` shifted left by `offset` bits, zeros filling the low bits. Only the low 6 bits of `offset` count, so
/// 64 shifts by 0.
int64_t Elm_Kernel_Bitwise_shiftLeftBy(int64_t offset, int64_t a);
/// Returns `a` shifted right by `offset` bits, copies of the sign bit filling the high bits. Only the low 6 bits of
/// `offset` count, so 64 shifts by 0.
int64_t Elm_Kernel_Bitwise_shiftRightBy(int64_t offset, int64_t a);
/// Returns `a` shifted right by `offset` bits, zeros filling the high bits. Only the low 6 bits of `offset` count, so
/// 64 shifts by 0. The result is the bits of an Int, although its C type is unsigned.
uint64_t Elm_Kernel_Bitwise_shiftRightZfBy(int64_t offset, int64_t a);

//===----------------------------------------------------------------------===//
// Char Module (elm/core)
//===----------------------------------------------------------------------===//

/// Returns `code` as a Char, or U+FFFD when `code` is below 0 or above 0x10FFFF. A surrogate code is returned
/// unchanged.
uint32_t Elm_Kernel_Char_fromCode(int64_t code);
/// Returns the code point of the Char `c_raw`.
int64_t Elm_Kernel_Char_toCode(uint64_t c_raw);
/// Returns the Unicode simple lowercase mapping of the Char `c_raw`, or that Char when it has none.
uint32_t Elm_Kernel_Char_toLower(uint64_t c_raw);
/// Returns the Unicode simple uppercase mapping of the Char `c_raw`, or that Char when it has none.
uint32_t Elm_Kernel_Char_toUpper(uint64_t c_raw);
/// Returns what `Char.toLower` returns: no locale is consulted.
uint32_t Elm_Kernel_Char_toLocaleLower(uint64_t c_raw);
/// Returns what `Char.toUpper` returns: no locale is consulted.
uint32_t Elm_Kernel_Char_toLocaleUpper(uint64_t c_raw);

//===----------------------------------------------------------------------===//
// String Module (elm/core)
//===----------------------------------------------------------------------===//

// Lengths and indices count UTF-16 code units. The functions that give a Char to a closure, or take a String apart
// into Chars, treat a surrogate pair as one Char.

/// Returns the length of `str` in UTF-16 code units.
int64_t Elm_Kernel_String_length(HPtr str);
/// Returns `a` followed by `b`. When either is empty, the other is returned.
HPtr Elm_Kernel_String_append(HPtr a, HPtr b);
/// Returns the Strings of `stringList` in order, with `sep` between each two of them.
HPtr Elm_Kernel_String_join(HPtr sep, HPtr stringList);
/// Returns `str` with the Char `c_raw` in front. A Char above U+FFFF is written as a surrogate pair.
HPtr Elm_Kernel_String_cons(uint64_t c_raw, HPtr str);
/// Returns `Just (first, rest)`, the first Char of `str` and the String after it, or Nothing when `str` is empty.
HPtr Elm_Kernel_String_uncons(HPtr str);
/// Returns the String of the Chars in the list `chars`, in order.
HPtr Elm_Kernel_String_fromList(HPtr chars);
/// Returns the units of `str` from `start` up to, not including, `end`. A negative index counts from the end, and
/// both are then clamped to the String. An empty range gives `""`.
HPtr Elm_Kernel_String_slice(int64_t start, int64_t end, HPtr str);
/// Returns the pieces of `str` between occurrences of `sep`, found from the left without overlapping. An empty `sep`
/// splits `str` into one String per Char, and an empty `str` gives `[ "" ]`.
HPtr Elm_Kernel_String_split(HPtr sep, HPtr str);
/// Returns the lines of `str`, split at each CR LF, CR or LF, which are not kept. A break at the end gives a final
/// empty line, and an empty `str` gives `[ "" ]`.
HPtr Elm_Kernel_String_lines(HPtr str);
/// Returns the words of `str`: the pieces between runs of white space, as JavaScript's `\s` defines it, after
/// trimming both ends. A blank `str` gives `[ "" ]`.
HPtr Elm_Kernel_String_words(HPtr str);
/// Returns `str` with its Chars in reverse order. A surrogate pair stays in order.
HPtr Elm_Kernel_String_reverse(HPtr str);
/// Returns `str` with each Char replaced by its Unicode simple uppercase mapping. No locale is consulted.
HPtr Elm_Kernel_String_toUpper(HPtr str);
/// Returns `str` with each Char replaced by its Unicode simple lowercase mapping. No locale is consulted.
HPtr Elm_Kernel_String_toLower(HPtr str);
/// Returns `str` without the white space at both ends, as JavaScript's `\s` defines it.
HPtr Elm_Kernel_String_trim(HPtr str);
/// Returns `str` without the white space at its start, as JavaScript's `\s` defines it.
HPtr Elm_Kernel_String_trimLeft(HPtr str);
/// Returns `str` without the white space at its end, as JavaScript's `\s` defines it.
HPtr Elm_Kernel_String_trimRight(HPtr str);
/// Returns True when `str` begins with `prefix`. An empty `prefix` always matches.
HPtr Elm_Kernel_String_startsWith(HPtr prefix, HPtr str);
/// Returns True when `str` ends with `suffix`. An empty `suffix` always matches.
HPtr Elm_Kernel_String_endsWith(HPtr suffix, HPtr str);
/// Returns True when `needle` occurs in `haystack`. An empty `needle` always does.
HPtr Elm_Kernel_String_contains(HPtr needle, HPtr haystack);
/// Returns the list of the indices in `haystack` at which `needle` occurs, increasing. The search resumes after the
/// end of each occurrence, so `"aa"` in `"aaaa"` gives `[ 0, 2 ]`. An empty `needle` gives `[]`.
HPtr Elm_Kernel_String_indexes(HPtr needle, HPtr haystack);
/// Returns `Just` the Int that `str` spells in decimal, or Nothing. `str` must be an optional `+` or `-` and at least
/// one digit, with nothing else, be at most 64 units long, and give a value that fits in 64 bits.
HPtr Elm_Kernel_String_toInt(HPtr str);
/// Returns `Just` the Float that `str` spells, or Nothing. `str` may be a decimal number with an optional sign,
/// fraction and exponent, or `Infinity` with an optional sign. A hexadecimal number is read only with a capital `X`.
/// An empty String, white space anywhere, a lower-case `x`, `b` or `o`, or more than 127 units give Nothing. A number
/// too large gives an infinity.
HPtr Elm_Kernel_String_toFloat(HPtr str);
/// Returns the text of the boxed Int or Float `n`, as the variants below do. `n` must point to a heap object.
HPtr Elm_Kernel_String_fromNumber(HPtr n);
/// Returns the decimal text of `n`, with a leading `-` when it is negative.
HPtr Elm_Kernel_String_fromNumber_Int  (int64_t n);
/// Returns the shortest text that reads back as `n`, in the format of JavaScript's `Number.prototype.toString`.
HPtr Elm_Kernel_String_fromNumber_Float(double  n);
/// Returns the decimal text of `n`, as the Int variant of `String.fromNumber` does. The `eco.string.from_int`
/// intrinsic calls it.
HPtr elm_string_from_int(int64_t n);
/// Returns the text of `f`, as the Float variant of `String.fromNumber` does. The `eco.string.from_float` intrinsic
/// calls it.
HPtr elm_string_from_double(double f);
/// Returns `str` with each Char replaced by the Char that `closure` returns for it. `closure` is called once per
/// Char, first to last. A `closure` that returns its Char boxed aborts the process.
HPtr Elm_Kernel_String_map(HPtr closure, HPtr str);
/// Returns the Chars of `str` for which `closure` returns True. `closure` is called once per Char, first to last.
HPtr Elm_Kernel_String_filter(HPtr closure, HPtr str);
/// Returns True when `closure` returns True for some Char of `str`. Chars are tried first to last, and the first True
/// stops the search. An empty `str` gives False.
HPtr Elm_Kernel_String_any(HPtr closure, HPtr str);
/// Returns True when `closure` returns True for every Char of `str`. Chars are tried first to last, and the first
/// False stops the search. An empty `str` gives True.
HPtr Elm_Kernel_String_all(HPtr closure, HPtr str);
/// Returns the result of folding `str` from its first Char to its last. `closure` takes a Char and the accumulator,
/// which starts as `acc`, and returns the next accumulator. An empty `str` gives `acc`. An Int, Float or
/// Char accumulator is returned boxed.
HPtr Elm_Kernel_String_foldl(HPtr closure, HPtr acc, HPtr str);
/// Returns the result of folding `str` from its last Char to its first. `closure` takes a Char and the accumulator,
/// which starts as `acc`, and returns the next accumulator. An empty `str` gives `acc`. An Int, Float or
/// Char accumulator is returned boxed.
HPtr Elm_Kernel_String_foldr(HPtr closure, HPtr acc, HPtr str);

//===----------------------------------------------------------------------===//
// List Module (elm/core)
//===----------------------------------------------------------------------===//

/// Returns the list with `head` in front of `tail`. `head` is stored boxed, so it must not be an Int, Float or Char,
/// which a list holds raw.
HPtr Elm_Kernel_List_cons(HPtr head, HPtr tail);
/// Returns the list with the Int `head` in front of `tail`, stored raw.
HPtr Elm_Kernel_List_cons_Int  (int64_t  head, HPtr tail);
/// Returns the list with the Float `head` in front of `tail`, stored raw.
HPtr Elm_Kernel_List_cons_Float(double   head, HPtr tail);
/// Returns the list with the Char `head_raw` in front of `tail`, stored raw.
HPtr Elm_Kernel_List_cons_Char (uint64_t head_raw, HPtr tail);
/// Returns `array` unchanged. Despite its name, the argument must already be a list, which is asserted: the kernels
/// that return arrays to elm/core's list code in JavaScript return lists here.
HPtr Elm_Kernel_List_fromArray(HPtr array);
/// Returns `list` unchanged, despite its name: the kernels that take an array in JavaScript take a list here. A heap
/// object that is not a list gives an empty array.
HPtr Elm_Kernel_List_toArray(HPtr list);
/// Returns the elements of `list` in reverse order.
HPtr Elm_Kernel_List_reverse(HPtr list);
/// Returns `a` followed by `b`. When either is empty, the other is returned; otherwise the result shares `b`.
HPtr Elm_Kernel_List_append(HPtr a, HPtr b);
/// Returns the elements of every list in `listOfLists`, in order, as one list.
HPtr Elm_Kernel_List_concat(HPtr listOfLists);
/// Returns the first `n` elements of `list`, or all of them when there are fewer. An `n` of 0 or less gives `[]`.
HPtr Elm_Kernel_List_take(int64_t n, HPtr list);
/// Returns `list` without its first `n` elements, or `[]` when there are no more than `n`. An `n` of 0 or less gives
/// `list`.
HPtr Elm_Kernel_List_drop(int64_t n, HPtr list);
/// Returns the list of the results of calling `closure` with one element from each of `xs` and `ys`, position by
/// position. The result is as long as the shortest list. `closure` is called once per position, in order, and each
/// result is stored as `closure` returned it, raw or boxed.
HPtr Elm_Kernel_List_map2(HPtr closure, HPtr xs, HPtr ys);
/// Returns the list of the results of calling `closure` with one element from each of `xs`, `ys` and `zs`, position
/// by position. The result is as long as the shortest list. `closure` is called once per position, in order, and each
/// result is stored as `closure` returned it, raw or boxed.
HPtr Elm_Kernel_List_map3(HPtr closure, HPtr xs, HPtr ys, HPtr zs);
/// Returns the list of the results of calling `closure` with one element from each of `ws`, `xs`, `ys` and `zs`,
/// position by position. The result is as long as the shortest list. `closure` is called once per position, in order,
/// and each result is stored as `closure` returned it, raw or boxed.
HPtr Elm_Kernel_List_map4(HPtr closure, HPtr ws, HPtr xs, HPtr ys, HPtr zs);
/// Returns the list of the results of calling `closure` with one element from each of `vs`, `ws`, `xs`, `ys` and
/// `zs`, position by position. The result is as long as the shortest list. `closure` is called once per position, in
/// order, and each result is stored as `closure` returned it, raw or boxed.
HPtr Elm_Kernel_List_map5(HPtr closure, HPtr vs, HPtr ws, HPtr xs, HPtr ys, HPtr zs);
/// Returns what `List.map2` returns, for a `closure` whose result is an Int. Each result is stored raw, and a
/// `closure` that returns it boxed aborts the process.
HPtr Elm_Kernel_List_map2_Int  (HPtr closure, HPtr xs, HPtr ys);
/// Returns what `List.map2` returns, for a `closure` whose result is a Float. Each result is stored raw, and a
/// `closure` that returns it boxed aborts the process.
HPtr Elm_Kernel_List_map2_Float(HPtr closure, HPtr xs, HPtr ys);
/// Returns what `List.map2` returns, for a `closure` whose result is a Char. Each result is stored raw, and a
/// `closure` that returns it boxed aborts the process.
HPtr Elm_Kernel_List_map2_Char (HPtr closure, HPtr xs, HPtr ys);
/// Returns what `List.map3` returns, for a `closure` whose result is an Int. Each result is stored raw, and a
/// `closure` that returns it boxed aborts the process.
HPtr Elm_Kernel_List_map3_Int  (HPtr closure, HPtr xs, HPtr ys, HPtr zs);
/// Returns what `List.map3` returns, for a `closure` whose result is a Float. Each result is stored raw, and a
/// `closure` that returns it boxed aborts the process.
HPtr Elm_Kernel_List_map3_Float(HPtr closure, HPtr xs, HPtr ys, HPtr zs);
/// Returns what `List.map3` returns, for a `closure` whose result is a Char. Each result is stored raw, and a
/// `closure` that returns it boxed aborts the process.
HPtr Elm_Kernel_List_map3_Char (HPtr closure, HPtr xs, HPtr ys, HPtr zs);
/// Returns what `List.map4` returns, for a `closure` whose result is an Int. Each result is stored raw, and a
/// `closure` that returns it boxed aborts the process.
HPtr Elm_Kernel_List_map4_Int  (HPtr closure, HPtr ws, HPtr xs, HPtr ys, HPtr zs);
/// Returns what `List.map4` returns, for a `closure` whose result is a Float. Each result is stored raw, and a
/// `closure` that returns it boxed aborts the process.
HPtr Elm_Kernel_List_map4_Float(HPtr closure, HPtr ws, HPtr xs, HPtr ys, HPtr zs);
/// Returns what `List.map4` returns, for a `closure` whose result is a Char. Each result is stored raw, and a
/// `closure` that returns it boxed aborts the process.
HPtr Elm_Kernel_List_map4_Char (HPtr closure, HPtr ws, HPtr xs, HPtr ys, HPtr zs);
/// Returns what `List.map5` returns, for a `closure` whose result is an Int. Each result is stored raw, and a
/// `closure` that returns it boxed aborts the process.
HPtr Elm_Kernel_List_map5_Int  (HPtr closure, HPtr vs, HPtr ws, HPtr xs, HPtr ys, HPtr zs);
/// Returns what `List.map5` returns, for a `closure` whose result is a Float. Each result is stored raw, and a
/// `closure` that returns it boxed aborts the process.
HPtr Elm_Kernel_List_map5_Float(HPtr closure, HPtr vs, HPtr ws, HPtr xs, HPtr ys, HPtr zs);
/// Returns what `List.map5` returns, for a `closure` whose result is a Char. Each result is stored raw, and a
/// `closure` that returns it boxed aborts the process.
HPtr Elm_Kernel_List_map5_Char (HPtr closure, HPtr vs, HPtr ws, HPtr xs, HPtr ys, HPtr zs);
/// Returns `list` sorted by the key that `closure` returns for each element, in the order `compare` gives the keys.
/// `closure` is called once per element. The sort is stable. Float keys follow the order of `Utils.compare`, so NaN
/// sorts last.
HPtr Elm_Kernel_List_sortBy(HPtr closure, HPtr list);
/// Returns `list` sorted by `closure`, which takes two elements and returns their Order. The sort is stable.
HPtr Elm_Kernel_List_sortWith(HPtr closure, HPtr list);

//===----------------------------------------------------------------------===//
// Utils Module (elm/core)
//===----------------------------------------------------------------------===//

// The functions that take words compare what the values mean. `equal` and `notEqual` tell two embedded constants
// apart by the words themselves, and treat the constant `""` as equal to any String of length 0. The ordering
// functions (`compare`, `cmp3`, `lt`, `le`, `gt` and `ge`) cannot tell two embedded constants apart, and treat them
// as equal.
//
// Two Floats compared with `lt`, `le`, `gt` or `ge` follow IEEE 754: no ordering with NaN holds. `equal` and
// `notEqual` follow it too, except that two identical words are equal, even when they refer to a boxed NaN or to a
// value holding one. `compare` uses a total order instead, in which NaN equals NaN and is above every number.

/// Returns the Order of two comparable values: numbers, Chars, Strings, or tuples or lists of them. `a` and `b` must
/// be of such a type.
HPtr Elm_Kernel_Utils_compare(HPtr a, HPtr b);
/// Returns the Order of two Ints.
HPtr Elm_Kernel_Utils_compare_Int  (int64_t  a, int64_t  b);
/// Returns the Order of two Floats. NaN equals NaN and is above every number, and -0 equals 0.
HPtr Elm_Kernel_Utils_compare_Float(double   a, double   b);
/// Returns the Order of two Chars, by code point.
HPtr Elm_Kernel_Utils_compare_Char (uint64_t a_raw, uint64_t b_raw);
/// Returns a number whose sign is the order of `a` and `b`: negative, zero or positive for LT, EQ or GT, as
/// `Utils.compare` gives. Only the sign means anything.
int64_t Elm_Kernel_Utils_cmp3(HPtr a, HPtr b);
/// Returns a number whose sign is the order of two Strings by UTF-16 code units. Only the sign means anything.
/// Allocates nothing on the GC heap.
int64_t eco_string_cmp3(HPtr a, HPtr b);
/// Returns the Order of two Strings by UTF-16 code units. Allocates nothing on the GC heap.
HPtr    eco_string_cmp_order(HPtr a, HPtr b);
/// Returns the String `a` followed by `b`. When either is empty, the other is returned. The `eco.string.append`
/// intrinsic calls it.
HPtr eco_string_append(HPtr a, HPtr b);
/// Returns the list `a` followed by `b`. When either is empty, the other is returned. The `eco.list.append` intrinsic
/// calls it.
HPtr eco_list_append(HPtr a, HPtr b);
/// Returns LT, EQ or GT for a negative, zero or positive `sign`. It must allocate nothing: lowered code calls it as a
/// function that cannot run a collection.
HPtr    eco_order_from_sign(int64_t sign);
/// Returns True when `a` and `b` are equal values. Two Dicts are compared by their entries, not by the shape of their
/// trees. A function is equal only to itself, the same heap object. Allocates nothing on the GC heap.
HPtr Elm_Kernel_Utils_equal(HPtr a, HPtr b);
/// Returns False when `Utils.equal` returns True, and True otherwise. Allocates nothing on the GC heap.
HPtr Elm_Kernel_Utils_notEqual(HPtr a, HPtr b);
/// Returns True when `a` is less than `b`. Two boxed Floats are compared as IEEE 754 defines; any other values follow
/// the order of `Utils.compare`.
HPtr Elm_Kernel_Utils_lt(HPtr a, HPtr b);
/// Returns True when `a` is less than or equal to `b`. Two boxed Floats are compared as IEEE 754 defines; any other
/// values follow the order of `Utils.compare`.
HPtr Elm_Kernel_Utils_le(HPtr a, HPtr b);
/// Returns True when `a` is greater than `b`. Two boxed Floats are compared as IEEE 754 defines; any other values
/// follow the order of `Utils.compare`.
HPtr Elm_Kernel_Utils_gt(HPtr a, HPtr b);
/// Returns True when `a` is greater than or equal to `b`. Two boxed Floats are compared as IEEE 754 defines; any
/// other values follow the order of `Utils.compare`.
HPtr Elm_Kernel_Utils_ge(HPtr a, HPtr b);
/// Returns `a` followed by `b`, which must both be Strings or both be lists. When either is empty, the other is
/// returned.
HPtr Elm_Kernel_Utils_append(HPtr a, HPtr b);
/// Returns True when the two Ints are equal.
HPtr Elm_Kernel_Utils_equal_Int     (int64_t  a, int64_t  b);
/// Returns True when the two Floats are equal. NaN is unequal to everything, and -0 equals 0.
HPtr Elm_Kernel_Utils_equal_Float   (double   a, double   b);
/// Returns True when the two Chars are the same code point.
HPtr Elm_Kernel_Utils_equal_Char    (uint64_t a_raw, uint64_t b_raw);
/// Returns True when the two Ints differ.
HPtr Elm_Kernel_Utils_notEqual_Int  (int64_t  a, int64_t  b);
/// Returns True when the two Floats differ. NaN differs from everything, itself included, and -0 equals 0.
HPtr Elm_Kernel_Utils_notEqual_Float(double   a, double   b);
/// Returns True when the two Chars are different code points.
HPtr Elm_Kernel_Utils_notEqual_Char (uint64_t a_raw, uint64_t b_raw);
/// Returns True when the Int `a` is less than the Int `b`.
HPtr Elm_Kernel_Utils_lt_Int        (int64_t  a, int64_t  b);
/// Returns True when the Float `a` is less than the Float `b`, and False when either is NaN.
HPtr Elm_Kernel_Utils_lt_Float      (double   a, double   b);
/// Returns True when the code point `a_raw` is less than the code point `b_raw`.
HPtr Elm_Kernel_Utils_lt_Char       (uint64_t a_raw, uint64_t b_raw);
/// Returns True when the Int `a` is less than or equal to the Int `b`.
HPtr Elm_Kernel_Utils_le_Int        (int64_t  a, int64_t  b);
/// Returns True when the Float `a` is less than or equal to the Float `b`, and False when either is NaN.
HPtr Elm_Kernel_Utils_le_Float      (double   a, double   b);
/// Returns True when the code point `a_raw` is less than or equal to the code point `b_raw`.
HPtr Elm_Kernel_Utils_le_Char       (uint64_t a_raw, uint64_t b_raw);
/// Returns True when the Int `a` is greater than the Int `b`.
HPtr Elm_Kernel_Utils_gt_Int        (int64_t  a, int64_t  b);
/// Returns True when the Float `a` is greater than the Float `b`, and False when either is NaN.
HPtr Elm_Kernel_Utils_gt_Float      (double   a, double   b);
/// Returns True when the code point `a_raw` is greater than the code point `b_raw`.
HPtr Elm_Kernel_Utils_gt_Char       (uint64_t a_raw, uint64_t b_raw);
/// Returns True when the Int `a` is greater than or equal to the Int `b`.
HPtr Elm_Kernel_Utils_ge_Int        (int64_t  a, int64_t  b);
/// Returns True when the Float `a` is greater than or equal to the Float `b`, and False when either is NaN.
HPtr Elm_Kernel_Utils_ge_Float      (double   a, double   b);
/// Returns True when the code point `a_raw` is greater than or equal to the code point `b_raw`.
HPtr Elm_Kernel_Utils_ge_Char       (uint64_t a_raw, uint64_t b_raw);

/// Returns the Order value LT, an embedded constant. Allocates nothing.
HPtr Eco_Runtime_getOrderLT();
/// Returns the Order value EQ, an embedded constant. Allocates nothing.
HPtr Eco_Runtime_getOrderEQ();
/// Returns the Order value GT, an embedded constant. Allocates nothing.
HPtr Eco_Runtime_getOrderGT();

/// Does nothing: the Order values are embedded constants and need no GC roots. Hosts that run compiled code, such as
/// ecoc and EcoRunner, still call it at start-up when it is linked.
void Eco_Kernel_Order_register_gc_roots();

//===----------------------------------------------------------------------===//
// JsArray Module (elm/core)
//===----------------------------------------------------------------------===//

// An array holds all its elements in one kind, boxed or raw Int, raw Float or raw Char. An empty array has no kind
// yet and takes that of the first element stored in it. The functions that change an array return a new one. An
// index, size, count or offset declared as an `HPtr` must point to a heap Int.

/// Returns an empty array.
HPtr Elm_Kernel_JsArray_empty();
/// Returns an array holding only `value`. A boxed Int, Float or Char is stored raw.
HPtr Elm_Kernel_JsArray_singleton(HPtr value);
/// Returns the number of elements in `array`.
int64_t Elm_Kernel_JsArray_length(HPtr array);
/// Returns element `index` of `array`, boxed if the array holds it raw. `index` must be inside the array, which is
/// asserted.
HPtr Elm_Kernel_JsArray_unsafeGet(HPtr index, HPtr array);
/// Returns a copy of `array` with element `index` replaced by `value`, or an unchanged copy when `index` is outside
/// the array. A boxed Int, Float or Char is stored raw if the array holds that type raw.
HPtr Elm_Kernel_JsArray_unsafeSet(HPtr index, HPtr value, HPtr array);
/// Returns a copy of `array` with `value` added at the end. A boxed Int, Float or Char is stored raw if the array is
/// empty or holds that type raw.
HPtr Elm_Kernel_JsArray_push(HPtr value, HPtr array);
/// Returns the elements of `array` from `start` up to, not including, `end`. A negative index counts from the end of
/// the array, and both are then clamped to it. An empty range gives an empty array.
HPtr Elm_Kernel_JsArray_slice(HPtr start, HPtr end, HPtr array);
/// Returns `dest` followed by the leading elements of `source`, as many as bring the length up to `n`, or the
/// elements of `dest` alone when it already has `n` or more. Only the low 32 bits of `n` are used, unsigned. When
/// both arrays give elements to the result, they must hold them in the same kind, which is asserted.
HPtr Elm_Kernel_JsArray_appendN(HPtr n, HPtr dest, HPtr source);
/// Returns a copy of `array` with `value` inserted as element `index`. An index below 0 inserts at the front, and one
/// beyond the length at the end. `value` arrives boxed and is stored in the array's kind.
///
/// elm/core's JsArray does not have this function: the JsArray module of eco/system calls it.
HPtr Elm_Kernel_JsArray_unsafeInsert(int64_t index, HPtr value, HPtr array);
/// Returns a copy of `array` without element `index`, or an unchanged copy when `index` is outside the array.
///
/// elm/core's JsArray does not have this function: the JsArray module of eco/system calls it.
HPtr Elm_Kernel_JsArray_removeIndex(int64_t index, HPtr array);
/// Returns an array holding only the Int `v`, raw.
HPtr Elm_Kernel_JsArray_singleton_Int  (int64_t  v);
/// Returns an array holding only the Float `v`, raw.
HPtr Elm_Kernel_JsArray_singleton_Float(double   v);
/// Returns an array holding only the Char `v_raw`, raw.
HPtr Elm_Kernel_JsArray_singleton_Char (uint64_t v_raw);
/// Returns what `JsArray.unsafeGet` returns, for a raw `index`. The suffix describes the index: the element is still
/// returned boxed if the array holds it raw.
HPtr Elm_Kernel_JsArray_unsafeGet_Int  (int64_t  index, HPtr array);
/// Returns a copy of `array`, an array of Ints, with element `index` replaced by `value`, or an unchanged copy when
/// `index` is outside the array.
HPtr Elm_Kernel_JsArray_unsafeSet_Int  (int64_t  index, int64_t  value, HPtr array);
/// Returns a copy of `array`, an array of Floats, with element `index` replaced by `value`, or an unchanged copy when
/// `index` is outside the array.
HPtr Elm_Kernel_JsArray_unsafeSet_Float(int64_t  index, double   value, HPtr array);
/// Returns a copy of `array`, an array of Chars, with element `index` replaced by `value_raw`, or an unchanged copy
/// when `index` is outside the array.
HPtr Elm_Kernel_JsArray_unsafeSet_Char (int64_t  index, uint64_t value_raw, HPtr array);
/// Returns a copy of `array`, an array of Ints, with `v` added at the end.
HPtr Elm_Kernel_JsArray_push_Int       (int64_t  v, HPtr array);
/// Returns a copy of `array`, an array of Floats, with `v` added at the end.
HPtr Elm_Kernel_JsArray_push_Float     (double   v, HPtr array);
/// Returns a copy of `array`, an array of Chars, with `v_raw` added at the end.
HPtr Elm_Kernel_JsArray_push_Char      (uint64_t v_raw, HPtr array);
/// Returns what `JsArray.slice` returns, for raw indices and an array of any kind.
HPtr Elm_Kernel_JsArray_slice_Int      (int64_t  start, int64_t end, HPtr array);
/// Returns what `JsArray.appendN` returns, for a raw `n` and arrays of any kind.
HPtr Elm_Kernel_JsArray_appendN_Int    (int64_t  n, HPtr dest, HPtr source);
/// Returns an empty array.
HPtr elm_array_empty();
/// Returns an array holding only the Int `v`, raw.
HPtr elm_array_singleton_int(int64_t v);
/// Returns an array holding only the Float `v`, raw.
HPtr elm_array_singleton_float(double v);
/// Returns an array holding only the Char `v_raw`, raw.
HPtr elm_array_singleton_char(uint64_t v_raw);
/// Returns an array holding only `value`. A boxed Int, Float or Char is stored raw.
HPtr elm_array_singleton_box(HPtr value);
/// Returns a copy of `array`, an array of Ints, with `v` added at the end.
HPtr elm_array_push_int(int64_t v, HPtr array);
/// Returns a copy of `array`, an array of Floats, with `v` added at the end.
HPtr elm_array_push_float(double v, HPtr array);
/// Returns a copy of `array`, an array of Chars, with `v_raw` added at the end.
HPtr elm_array_push_char(uint64_t v_raw, HPtr array);
/// Returns a copy of `array` with `value` added at the end. A boxed Int, Float or Char is stored raw if the array is
/// empty or holds that type raw.
HPtr elm_array_push_box(HPtr value, HPtr array);
/// Returns what `JsArray.slice` returns, for raw indices.
HPtr elm_array_slice(int64_t start, int64_t end, HPtr array);
/// Returns what `JsArray.appendN` returns, for a raw `n`.
HPtr elm_array_append_n(int64_t n, HPtr dest, HPtr source);
/// Returns the array of the results of calling `closure` with `offset`, `offset + 1` and so on, `size` calls in
/// order. `size` must not be negative. An Int, Float or Char result is stored raw, even if `closure` returns it
/// boxed, and any other is stored boxed.
HPtr Elm_Kernel_JsArray_initialize(HPtr size, HPtr offset, HPtr closure);
/// Returns the pair of an array holding the first `max` elements of `list`, and the rest of the list. Only the low 32
/// bits of `max` are used, unsigned, and space for that many elements is allocated whatever the length of `list`.
HPtr Elm_Kernel_JsArray_initializeFromList(HPtr max, HPtr list);
/// Returns what `JsArray.initialize` returns, for a raw `size` and `offset`.
HPtr Elm_Kernel_JsArray_initialize_Int        (int64_t size, int64_t offset, HPtr closure);
/// Returns what `JsArray.initializeFromList` returns, for a raw `max`.
HPtr Elm_Kernel_JsArray_initializeFromList_Int(int64_t max, HPtr list);
/// Returns the array of the results of calling `closure` with each element of `array`, in order. An Int, Float
/// or Char result is stored raw, even if `closure` returns it boxed, and any other is stored boxed.
HPtr Elm_Kernel_JsArray_map(HPtr closure, HPtr array);
/// Returns the array of the results of calling `closure` with each element's index plus `offset`, and the element, in
/// order. An Int, Float or Char result is stored raw, even if `closure` returns it boxed, and any other is stored
/// boxed.
HPtr Elm_Kernel_JsArray_indexedMap(HPtr closure, HPtr offset, HPtr array);
/// Returns what `JsArray.indexedMap` returns, for a raw `offset`.
HPtr Elm_Kernel_JsArray_indexedMap_Int(HPtr closure, int64_t offset, HPtr array);
/// Returns what `JsArray.map` returns, for a `closure` whose result is an Int. Each result is stored raw, and a
/// `closure` that returns it boxed aborts the process.
HPtr Elm_Kernel_JsArray_map_Int  (HPtr closure, HPtr array);
/// Returns what `JsArray.map` returns, for a `closure` whose result is a Float. Each result is stored raw, and a
/// `closure` that returns it boxed aborts the process.
HPtr Elm_Kernel_JsArray_map_Float(HPtr closure, HPtr array);
/// Returns what `JsArray.map` returns, for a `closure` whose result is a Char. Each result is stored raw, and a
/// `closure` that returns it boxed aborts the process.
HPtr Elm_Kernel_JsArray_map_Char (HPtr closure, HPtr array);
/// Returns what `JsArray.indexedMap` returns, for a raw `offset` and a `closure` whose result is an Int. Each result
/// is stored raw, and a `closure` that returns it boxed aborts the process.
HPtr Elm_Kernel_JsArray_indexedMap_Int_Int  (HPtr closure, int64_t offset, HPtr array);
/// Returns what `JsArray.indexedMap` returns, for a raw `offset` and a `closure` whose result is a Float. Each result
/// is stored raw, and a `closure` that returns it boxed aborts the process.
HPtr Elm_Kernel_JsArray_indexedMap_Int_Float(HPtr closure, int64_t offset, HPtr array);
/// Returns what `JsArray.indexedMap` returns, for a raw `offset` and a `closure` whose result is a Char. Each result
/// is stored raw, and a `closure` that returns it boxed aborts the process.
HPtr Elm_Kernel_JsArray_indexedMap_Int_Char (HPtr closure, int64_t offset, HPtr array);
/// Returns what `JsArray.initialize` returns, for a raw `size` and `offset` and a `closure` whose result is an Int.
/// Each result is stored raw, and a `closure` that returns it boxed aborts the process.
HPtr Elm_Kernel_JsArray_initialize_Int_Int  (int64_t size, int64_t offset, HPtr closure);
/// Returns what `JsArray.initialize` returns, for a raw `size` and `offset` and a `closure` whose result is a Float.
/// Each result is stored raw, and a `closure` that returns it boxed aborts the process.
HPtr Elm_Kernel_JsArray_initialize_Int_Float(int64_t size, int64_t offset, HPtr closure);
/// Returns what `JsArray.initialize` returns, for a raw `size` and `offset` and a `closure` whose result is a Char.
/// Each result is stored raw, and a `closure` that returns it boxed aborts the process.
HPtr Elm_Kernel_JsArray_initialize_Int_Char (int64_t size, int64_t offset, HPtr closure);
/// Returns what `JsArray.initializeFromList` returns, for a raw `max` and a list of Ints. The process aborts if one
/// of the elements taken is not a raw Int.
HPtr Elm_Kernel_JsArray_initializeFromList_Int_Int  (int64_t max, HPtr list);
/// Returns what `JsArray.initializeFromList` returns, for a raw `max` and a list of Floats. The process aborts if one
/// of the elements taken is not a raw Float.
HPtr Elm_Kernel_JsArray_initializeFromList_Int_Float(int64_t max, HPtr list);
/// Returns what `JsArray.initializeFromList` returns, for a raw `max` and a list of Chars. The process aborts if one
/// of the elements taken is not a raw Char.
HPtr Elm_Kernel_JsArray_initializeFromList_Int_Char (int64_t max, HPtr list);
/// Returns the result of folding `array` from its first element to its last. `closure` takes an element and the
/// accumulator, which starts as `acc`, and returns the next accumulator. An empty array gives `acc`. An Int,
/// Float or Char accumulator is returned boxed.
HPtr Elm_Kernel_JsArray_foldl(HPtr closure, HPtr acc, HPtr array);
/// Returns the result of folding `array` from its last element to its first. `closure` takes an element and the
/// accumulator, which starts as `acc`, and returns the next accumulator. An empty array gives `acc`. An Int,
/// Float or Char accumulator is returned boxed.
HPtr Elm_Kernel_JsArray_foldr(HPtr closure, HPtr acc, HPtr array);

//===----------------------------------------------------------------------===//
// Debug Module (elm/core)
//===----------------------------------------------------------------------===//

/// Writes `tag`, `: `, the text of `value` and a newline to the calling thread's print destination, and returns
/// `value`. The text is that of the untyped `Debug.toString` below, except that, for as long as the outermost
/// constructor is one numbered 0 with one field, it is left out and only its field is printed.
HPtr Elm_Kernel_Debug_log(HPtr tag, HPtr value);
/// Writes `Debug.todo: `, `message` and a newline to stderr, then ends the process with status 1. It does not throw.
/// It writes to stderr, not to the calling thread's print destination, which may be a capture stream nobody reads.
[[noreturn]] HPtr Elm_Kernel_Debug_todo(HPtr message);
/// Returns the text of `value`, printed without its type. Of constructors, only True and False are printed by name.
/// Record fields are printed as `f0`, `f1` and so on, and `()`, `[]`, `""` and Nothing all as `<empty>`.
HPtr Elm_Kernel_Debug_toString(HPtr value);
/// Returns the text of `value`, printed as the type `type_id`, an id in the program's type graph. That gives the
/// names of its constructors.
HPtr Elm_Kernel_Debug_toString_typed(HPtr value, int64_t type_id);
/// Returns the text of the Int `v`, printed as the type `type_id`.
HPtr Elm_Kernel_Debug_toString_typed_Int(int64_t v, int64_t type_id);
/// Returns the text of the Float `v`, printed as the type `type_id`.
HPtr Elm_Kernel_Debug_toString_typed_Float(double v, int64_t type_id);
/// Returns the text of the Char `c_raw`, printed as the type `type_id`.
HPtr Elm_Kernel_Debug_toString_typed_Char(uint64_t c_raw, int64_t type_id);
/// Ends the process as `Debug.todo` does. It is the variant for a call whose type is Int.
[[noreturn]] int64_t Elm_Kernel_Debug_todo_Int(HPtr message);
/// Ends the process as `Debug.todo` does. It is the variant for a call whose type is Float.
[[noreturn]] double Elm_Kernel_Debug_todo_Float(HPtr message);
/// Ends the process as `Debug.todo` does. It is the variant for a call whose type is Char.
[[noreturn]] uint32_t Elm_Kernel_Debug_todo_Char(HPtr message);

//===----------------------------------------------------------------------===//
// Platform Module (elm/core)
//===----------------------------------------------------------------------===//

/// Returns one Cmd or Sub that stands for all those in the list `commands`.
HPtr Elm_Kernel_Platform_batch(HPtr commands);
/// Returns the Cmd or Sub `cmd` with `closure` to be applied to each message it produces.
HPtr Elm_Kernel_Platform_map(HPtr closure, HPtr cmd);
/// Returns a Task that sends `msg` to the program each time it runs, then succeeds with `()`. The program's `update`
/// has run for `msg` when the Task succeeds. `router` is the one the effect manager was given.
HPtr Elm_Kernel_Platform_sendToApp(HPtr router, HPtr msg);
/// Returns a Task that puts `msg` in the mailbox of the effect manager that `router` belongs to, each time it runs,
/// then succeeds with `()`.
HPtr Elm_Kernel_Platform_sendToSelf(HPtr router, HPtr msg);
/// Runs the program `impl`, a record of `init`, `update` and `subscriptions`, and returns when its event loop ends.
/// The model comes from calling `init` with the program's flags; the effect managers must already be registered. The
/// result carries no information.
HPtr Elm_Kernel_Platform_worker(HPtr impl);
/// Returns a Cmd or Sub holding `value`, for the effect manager named by the String `home`.
HPtr Elm_Kernel_Platform_leaf(HPtr home, HPtr value);
/// Returns what `Platform.leaf` returns, holding the Int `v` raw.
HPtr Elm_Kernel_Platform_leaf_Int(HPtr home, int64_t v);
/// Returns what `Platform.leaf` returns, holding the Float `v` raw.
HPtr Elm_Kernel_Platform_leaf_Float(HPtr home, double v);
/// Returns what `Platform.leaf` returns, holding the Char `c_raw` raw.
HPtr Elm_Kernel_Platform_leaf_Char(HPtr home, uint64_t c_raw);
/// Registers the incoming port `name`, whose values have the type `typeId` of the program's type graph, and returns
/// `()`. The process aborts if a port or effect manager of that name is already registered. Generated code calls it
/// before `Platform.worker`.
HPtr Elm_Kernel_Platform_registerIncomingPort(HPtr name, int64_t typeId);
/// Registers the outgoing port `name`, whose values have the type `typeId` of the program's type graph, and returns
/// `()`. The process aborts if a port or effect manager of that name is already registered. Generated code calls it
/// before `Platform.worker`.
HPtr Elm_Kernel_Platform_registerOutgoingPort(HPtr name, int64_t typeId);
/// Records that the flags a host gives the program have the type `typeId` of the program's type graph, and returns
/// `()`. Generated code calls it before `Platform.worker`.
HPtr Elm_Kernel_Platform_registerFlagsType(int64_t typeId);
/// Records `thunk`, a function from `()` to flags, and returns `()`. `Platform.worker` calls it to make the flags
/// instead of taking them from a host. Generated code calls it before `Platform.worker`.
HPtr Elm_Kernel_Platform_registerFlagsInit(HPtr thunk);

//===----------------------------------------------------------------------===//
// Process Module (elm/core)
//===----------------------------------------------------------------------===//

/// Returns a Task that succeeds with `()` after `time` milliseconds, counted from each time it runs. Killing the
/// process withdraws the timer. A `time` that is NaN, or more than 2^31 - 1 in magnitude, counts as 1 ms. Any other
/// `time` of 0 or less only lets other processes run.
HPtr Elm_Kernel_Process_sleep(double time);

//===----------------------------------------------------------------------===//
// Scheduler Module (elm/core)
//===----------------------------------------------------------------------===//

/// Returns a Task that succeeds with `value`.
HPtr Elm_Kernel_Scheduler_succeed(HPtr value);
/// Returns a Task that fails with `error`.
HPtr Elm_Kernel_Scheduler_fail(HPtr error);
/// Returns a Task that succeeds with the Int `value`, held raw.
HPtr Elm_Kernel_Scheduler_succeed_Int  (int64_t  value);
/// Returns a Task that succeeds with the Float `value`, held raw.
HPtr Elm_Kernel_Scheduler_succeed_Float(double   value);
/// Returns a Task that succeeds with the Char `value_raw`, held raw.
HPtr Elm_Kernel_Scheduler_succeed_Char (uint64_t value_raw);
/// Returns a Task that fails with the Int `error`, held raw.
HPtr Elm_Kernel_Scheduler_fail_Int  (int64_t  error);
/// Returns a Task that fails with the Float `error`, held raw.
HPtr Elm_Kernel_Scheduler_fail_Float(double   error);
/// Returns a Task that fails with the Char `error_raw`, held raw.
HPtr Elm_Kernel_Scheduler_fail_Char (uint64_t error_raw);
/// Returns a Task that runs `task` and, if it succeeds, the Task that `closure` returns for its value.
HPtr Elm_Kernel_Scheduler_andThen(HPtr closure, HPtr task);
/// Returns a Task that runs `task` and, if it fails, the Task that `closure` returns for its error.
HPtr Elm_Kernel_Scheduler_onError(HPtr closure, HPtr task);
/// Returns a Task that starts a new process running `task`, each time it runs, and succeeds with that process without
/// waiting for it. Creating the Task starts nothing.
HPtr Elm_Kernel_Scheduler_spawn(HPtr task);
/// Returns a Task that, when it runs, stops `process` and succeeds with `()`. The process takes no further step, and
/// what it is waiting for is cancelled if that can be cancelled. A finished process is left alone, and a process that
/// kills itself is not stopped.
HPtr Elm_Kernel_Scheduler_kill(HPtr process);

//===----------------------------------------------------------------------===//
// VirtualDom Module (elm/virtual-dom)
//===----------------------------------------------------------------------===//

// Nodes and attributes (facts) are plain values with the layout of the `Node` and `Fact` types of eco/system's
// `Html.Dom`. Nothing here renders them. The `no*` functions are the checks elm/virtual-dom makes against script
// injection: each returns its argument unchanged unless its comment says otherwise.

/// Returns a text node holding `str`.
HPtr Elm_Kernel_VirtualDom_text(HPtr str);
/// Returns an element named `tag`, in no namespace, with the attributes `factList` and the child nodes `kidList`.
HPtr Elm_Kernel_VirtualDom_node(HPtr tag, HPtr factList, HPtr kidList);
/// Returns an element named `tag` in the namespace `ns`, with the attributes `factList` and the child nodes
/// `kidList`.
HPtr Elm_Kernel_VirtualDom_nodeNS(HPtr ns, HPtr tag, HPtr factList, HPtr kidList);
/// Returns an element named `tag`, in no namespace, with the attributes `factList` and the children `keyedKidList`, a
/// list of pairs of a String key and a node.
HPtr Elm_Kernel_VirtualDom_keyedNode(HPtr tag, HPtr factList, HPtr keyedKidList);
/// Returns an element named `tag` in the namespace `ns`, with the attributes `factList` and the children
/// `keyedKidList`, a list of pairs of a String key and a node.
HPtr Elm_Kernel_VirtualDom_keyedNodeNS(HPtr ns, HPtr tag, HPtr factList, HPtr keyedKidList);
/// Returns a fact that sets the attribute `key` to the String `value`.
HPtr Elm_Kernel_VirtualDom_attribute(HPtr key, HPtr value);
/// Returns a fact that sets the attribute `key` in the namespace `ns` to the String `value`.
HPtr Elm_Kernel_VirtualDom_attributeNS(HPtr ns, HPtr key, HPtr value);
/// Returns a fact that sets the property `key` to the JSON value `value`.
HPtr Elm_Kernel_VirtualDom_property(HPtr key, HPtr value);
/// Returns a fact that sets the style property `key` to the String `value`.
HPtr Elm_Kernel_VirtualDom_style(HPtr key, HPtr value);
/// Returns a fact that handles the event named `event` with the handler `decoder`. It has no taggers yet.
HPtr Elm_Kernel_VirtualDom_on(HPtr event, HPtr decoder);
/// Returns a node holding `closure` and `vnode`, whose messages `closure` is to be applied to. Taggers of nested
/// nodes are not composed.
HPtr Elm_Kernel_VirtualDom_map(HPtr closure, HPtr vnode);
/// Returns a copy of the event fact `fact` with `closure` in front of its taggers, so that the outermost tagger is
/// first. Any other fact is returned unchanged.
HPtr Elm_Kernel_VirtualDom_mapAttribute(HPtr closure, HPtr fact);
/// Returns the node that `thunk` gives when it is called with `()`, which happens at once: nothing is deferred or
/// memoised.
///
/// It implements a full call of `VirtualDom.lazy` to `lazy8`. `thunk` is a partial application holding the view
/// function and then its arguments, each in its own kind, which is what a renderer would compare to memoise.
HPtr Elm_Kernel_VirtualDom_lazyThunk(HPtr thunk);
/// Returns `"p"` when `tag` is `script` in any ASCII case, and `tag` otherwise.
HPtr Elm_Kernel_VirtualDom_noScript(HPtr tag);
/// Returns `key` with `data-` in front when it begins with `on` or is `formaction`, in any ASCII case, and `key`
/// otherwise.
HPtr Elm_Kernel_VirtualDom_noOnOrFormAction(HPtr key);
/// Returns `key` with `data-` in front when it is exactly `innerHTML`, `outerHTML` or `formAction`, and `key`
/// otherwise.
HPtr Elm_Kernel_VirtualDom_noInnerHtmlOrFormAction(HPtr key);
/// Returns `""` when the String `value` begins with `javascript:`, in any ASCII case and with any white space before
/// each character, and `value` otherwise.
HPtr Elm_Kernel_VirtualDom_noJavaScriptUri(HPtr value);
/// Returns `""` when the String `value` begins with `javascript:` or with `data:text/html` followed by `,` or `;`, in
/// any ASCII case and with any white space before each character, and `value` otherwise.
HPtr Elm_Kernel_VirtualDom_noJavaScriptOrHtmlUri(HPtr value);
/// Returns the JSON String `""` when the text JavaScript's `String` gives for the JSON value `value` is one that
/// `noJavaScriptOrHtmlUri` rejects, and `value` otherwise. Only JSON Strings and arrays can be rejected.
HPtr Elm_Kernel_VirtualDom_noJavaScriptOrHtmlJson(HPtr value);

//===----------------------------------------------------------------------===//
// Browser Module (elm/browser)
//===----------------------------------------------------------------------===//

/// Returns `impl` unchanged.
HPtr Elm_Kernel_Browser_element(HPtr impl);
/// Returns `impl` unchanged.
HPtr Elm_Kernel_Browser_document(HPtr impl);
/// Returns `impl` unchanged.
HPtr Elm_Kernel_Browser_application(HPtr impl);
/// Ends the process with "Browser.Navigation.load is not supported natively".
HPtr Elm_Kernel_Browser_load(HPtr url);
/// Ends the process with "Browser.Navigation.reload is not supported natively". `skipCache` is a Bool.
HPtr Elm_Kernel_Browser_reload(HPtr skipCache);
/// Ends the process with "Browser.Navigation.pushUrl is not supported natively".
HPtr Elm_Kernel_Browser_pushUrl(HPtr key, HPtr url);
/// Ends the process with "Browser.Navigation.replaceUrl is not supported natively".
HPtr Elm_Kernel_Browser_replaceUrl(HPtr key, HPtr url);
/// Ends the process with "Browser.Navigation.back/forward is not supported natively".
HPtr Elm_Kernel_Browser_go(HPtr key, int64_t steps);
/// Ends the process with "Browser.Dom.getViewport is not supported natively".
HPtr Elm_Kernel_Browser_getViewport();
/// Returns a Task that fails with the `Browser.Dom` error `NotFound id`.
HPtr Elm_Kernel_Browser_getViewportOf(HPtr id);
/// Ends the process with "Browser.Dom.setViewport is not supported natively".
HPtr Elm_Kernel_Browser_setViewport(double x, double y);
/// Returns a Task that fails with the `Browser.Dom` error `NotFound id`. `x` and `y` are ignored.
HPtr Elm_Kernel_Browser_setViewportOf(HPtr id, double x, double y);
/// Returns a Task that fails with the `Browser.Dom` error `NotFound id`.
HPtr Elm_Kernel_Browser_getElement(HPtr id);
/// Ends the process with "Browser.Events.on is not supported natively".
HPtr Elm_Kernel_Browser_on(HPtr node, HPtr eventName, HPtr handler);
/// Ends the process with "Browser.Events.on is not supported natively".
HPtr Elm_Kernel_Browser_decodeEvent(HPtr decoder, HPtr event);
/// Ends the process with "Browser.Events.on is not supported natively".
HPtr Elm_Kernel_Browser_doc();
/// Ends the process with "Browser.Events.on is not supported natively".
HPtr Elm_Kernel_Browser_window();
/// Ends the process with "Browser.Dom.getViewport is not supported natively".
HPtr Elm_Kernel_Browser_withWindow(HPtr closure);
/// Ends the process with "Browser.Events.onAnimationFrame is not supported natively".
HPtr Elm_Kernel_Browser_rAF();
/// Ends the process with "Browser.Events.onAnimationFrame is not supported natively".
HPtr Elm_Kernel_Browser_now();
/// Ends the process with "Browser.Events.onVisibilityChange is not supported natively".
HPtr Elm_Kernel_Browser_visibilityInfo();
/// Returns a Task that fails with the `Browser.Dom` error `NotFound id`. `functionName`, which is `focus` or `blur`,
/// is ignored.
HPtr Elm_Kernel_Browser_call(HPtr functionName, HPtr id);

//===----------------------------------------------------------------------===//
// Debugger Module (elm/browser)
//===----------------------------------------------------------------------===//

/// Ends the process with "The Elm debugger (Debugger.init) is not supported natively".
HPtr Elm_Kernel_Debugger_init(HPtr value);
/// Ends the process with "The Elm debugger (Debugger.isOpen) is not supported natively".
HPtr Elm_Kernel_Debugger_isOpen(HPtr popout);
/// Ends the process with "The Elm debugger (Debugger.open) is not supported natively".
HPtr Elm_Kernel_Debugger_open(HPtr popout);
/// Ends the process with "The Elm debugger (Debugger.scroll) is not supported natively".
HPtr Elm_Kernel_Debugger_scroll(HPtr popout);
/// Ends the process with "The Elm debugger (Debugger.messageToString) is not supported natively".
HPtr Elm_Kernel_Debugger_messageToString(HPtr message);
/// Ends the process with "The Elm debugger (Debugger.download) is not supported natively".
HPtr Elm_Kernel_Debugger_download(int64_t historyLength, HPtr json);
/// Ends the process with "The Elm debugger (Debugger.upload) is not supported natively".
HPtr Elm_Kernel_Debugger_upload();
/// Returns `value` unchanged.
HPtr Elm_Kernel_Debugger_unsafeCoerce(HPtr value);

//===----------------------------------------------------------------------===//
// Json Module (elm/json)
//===----------------------------------------------------------------------===//

// A decoder is a value: the functions that build one decode nothing. "Decodes" below says what the decoder does when
// `Json.run` or `Json.runOnString` runs it, and a decoder for one kind of JSON value fails on every other kind.

/// Returns the decoder that decodes a JSON string.
HPtr Elm_Kernel_Json_decodeString();
/// Returns the decoder that decodes a JSON true or false.
HPtr Elm_Kernel_Json_decodeBool();
/// Returns the decoder that decodes a JSON number with no fractional part, such as `1`, `1.0` or `1e3`, to an Int. It
/// fails on a number outside the 64-bit range.
HPtr Elm_Kernel_Json_decodeInt();
/// Returns the decoder that decodes any JSON number to a Float.
HPtr Elm_Kernel_Json_decodeFloat();
/// Returns a decoder that decodes JSON null to `fallback`.
HPtr Elm_Kernel_Json_decodeNull(HPtr fallback);
/// Returns a decoder that decodes JSON null to the Int `fallback`, held raw.
HPtr Elm_Kernel_Json_decodeNull_Int  (int64_t  fallback);
/// Returns a decoder that decodes JSON null to the Float `fallback`, held raw.
HPtr Elm_Kernel_Json_decodeNull_Float(double   fallback);
/// Returns a decoder that decodes JSON null to the Char `fallback_raw`, held raw.
HPtr Elm_Kernel_Json_decodeNull_Char (uint64_t fallback_raw);
/// Returns a decoder that decodes a JSON array to a list, each element with `decoder`. It fails with the error of the
/// first element that fails.
HPtr Elm_Kernel_Json_decodeList(HPtr decoder);
/// Returns a decoder that decodes a JSON array to an `Array`, each element with `decoder`. It fails with the error of
/// the first element that fails.
HPtr Elm_Kernel_Json_decodeArray(HPtr decoder);
/// Returns a decoder that decodes the field `fieldName` of a JSON object with `decoder`. It fails when there is no
/// such field.
HPtr Elm_Kernel_Json_decodeField(HPtr fieldName, HPtr decoder);
/// Returns a decoder that decodes element `index`, counted from 0, of a JSON array with `decoder`. It fails when
/// there is no such element.
HPtr Elm_Kernel_Json_decodeIndex(int64_t index, HPtr decoder);
/// Returns a decoder that decodes a JSON object to the list of its keys and values, in the object's order, each value
/// with `decoder`. It fails with the error of the first value that fails.
HPtr Elm_Kernel_Json_decodeKeyValuePairs(HPtr decoder);
/// Returns the decoder that gives any JSON value as it is.
HPtr Elm_Kernel_Json_decodeValue();
/// Returns a decoder that gives `value` for any JSON value.
HPtr Elm_Kernel_Json_succeed(HPtr value);
/// Returns a decoder that gives the Int `value`, held raw, for any JSON value.
HPtr Elm_Kernel_Json_succeed_Int  (int64_t  value);
/// Returns a decoder that gives the Float `value`, held raw, for any JSON value.
HPtr Elm_Kernel_Json_succeed_Float(double   value);
/// Returns a decoder that gives the Char `value_raw`, held raw, for any JSON value.
HPtr Elm_Kernel_Json_succeed_Char (uint64_t value_raw);
/// Returns a decoder that fails with `message` on every JSON value.
HPtr Elm_Kernel_Json_fail(HPtr message);
/// Returns a decoder that runs `decoder` and then, on the same JSON value, the decoder `closure` returns for its
/// result.
HPtr Elm_Kernel_Json_andThen(HPtr closure, HPtr decoder);
/// Returns a decoder that tries each decoder of the list `decoders` in order and gives the first success. When all
/// fail, it fails with all their errors.
HPtr Elm_Kernel_Json_oneOf(HPtr decoders);
/// Returns a decoder that runs `d1` and gives the result of calling `closure` with its value.
HPtr Elm_Kernel_Json_map1(HPtr closure, HPtr d1);
/// Returns a decoder that runs the two decoders `d1` to `d2` in order on the same JSON value and gives the result of
/// calling `closure` with their values. It fails with the first error.
HPtr Elm_Kernel_Json_map2(HPtr closure, HPtr d1, HPtr d2);
/// Returns a decoder that runs the three decoders `d1` to `d3` in order on the same JSON value and gives the result
/// of calling `closure` with their values. It fails with the first error.
HPtr Elm_Kernel_Json_map3(HPtr closure, HPtr d1, HPtr d2, HPtr d3);
/// Returns a decoder that runs the four decoders `d1` to `d4` in order on the same JSON value and gives the result of
/// calling `closure` with their values. It fails with the first error.
HPtr Elm_Kernel_Json_map4(HPtr closure, HPtr d1, HPtr d2, HPtr d3, HPtr d4);
/// Returns a decoder that runs the five decoders `d1` to `d5` in order on the same JSON value and gives the result of
/// calling `closure` with their values. It fails with the first error.
HPtr Elm_Kernel_Json_map5(HPtr closure, HPtr d1, HPtr d2, HPtr d3, HPtr d4, HPtr d5);
/// Returns a decoder that runs the six decoders `d1` to `d6` in order on the same JSON value and gives the result of
/// calling `closure` with their values. It fails with the first error.
HPtr Elm_Kernel_Json_map6(HPtr closure, HPtr d1, HPtr d2, HPtr d3, HPtr d4, HPtr d5, HPtr d6);
/// Returns a decoder that runs the seven decoders `d1` to `d7` in order on the same JSON value and gives the result
/// of calling `closure` with their values. It fails with the first error.
HPtr Elm_Kernel_Json_map7(HPtr closure, HPtr d1, HPtr d2, HPtr d3, HPtr d4, HPtr d5, HPtr d6, HPtr d7);
/// Returns a decoder that runs the eight decoders `d1` to `d8` in order on the same JSON value and gives the result
/// of calling `closure` with their values. It fails with the first error.
HPtr Elm_Kernel_Json_map8(HPtr closure, HPtr d1, HPtr d2, HPtr d3, HPtr d4, HPtr d5, HPtr d6, HPtr d7, HPtr d8);
/// Returns `Ok` the result of running `decoder` on the JSON value `value`, or `Err` the `Json.Decode.Error`.
HPtr Elm_Kernel_Json_run(HPtr decoder, HPtr value);
/// Returns `Ok` the result of running `decoder` on the JSON text `jsonString`, or `Err` the `Json.Decode.Error`. For
/// text that is not JSON the error is a `Failure` holding "This is not valid JSON! ", the parser's message, and the
/// text.
HPtr Elm_Kernel_Json_runOnString(HPtr decoder, HPtr jsonString);
/// Returns the JSON text of `value`. An `indent` above 0 puts each element or field on its own line, indented by
/// `indent` spaces per level, at most 10; 0 or less gives one line with no white space between tokens. An infinite
/// Float is written as `null`.
HPtr Elm_Kernel_Json_encode(int64_t indent, HPtr value);
/// Returns the JSON value for `value`. A boxed Int or Float gives a number, or null for NaN, and a boxed Char a
/// string. An array or object being built gives the finished array or object. A finished object keeps the last value
/// of a repeated key, orders its fields as JavaScript does, and has no `__proto__` field. Anything else, Strings and
/// Bools included, is returned unchanged.
HPtr Elm_Kernel_Json_wrap(HPtr value);
/// Returns the JSON number `value`.
HPtr Elm_Kernel_Json_wrap_Int  (int64_t  value);
/// Returns the JSON number `value`, or JSON null for NaN.
HPtr Elm_Kernel_Json_wrap_Float(double   value);
/// Returns the JSON string holding only the Char `value_raw`.
HPtr Elm_Kernel_Json_wrap_Char (uint64_t value_raw);
/// Returns JSON null. Allocates nothing.
HPtr Elm_Kernel_Json_encodeNull();
/// Returns an empty array to build on: the encoders `list`, `array` and `set` add to it with `Json.addEntry` and
/// finish it with `Json.wrap`. It is not a JSON value until then.
HPtr Elm_Kernel_Json_emptyArray();
/// Returns an empty object to build on: the encoders `object` and `dict` add to it with `Json.addField` and finish it
/// with `Json.wrap`. It is not a JSON value until then.
HPtr Elm_Kernel_Json_emptyObject();
/// Returns the array being built, `array`, with the JSON value `func` returns for `entry` added at the end. `array`
/// itself is not changed.
HPtr Elm_Kernel_Json_addEntry(HPtr func, HPtr entry, HPtr array);
/// Returns what `Json.addEntry` returns, for an Int `entry`, which `func` receives raw if it takes it raw.
HPtr Elm_Kernel_Json_addEntry_Int(HPtr func, int64_t entry, HPtr array);
/// Returns what `Json.addEntry` returns, for a Float `entry`, which `func` receives raw if it takes it raw.
HPtr Elm_Kernel_Json_addEntry_Float(HPtr func, double entry, HPtr array);
/// Returns what `Json.addEntry` returns, for the Char `entry_raw`, which `func` receives raw if it takes it raw.
HPtr Elm_Kernel_Json_addEntry_Char(HPtr func, uint64_t entry_raw, HPtr array);
/// Returns the object being built, `object`, with the field `key` added, holding the JSON value `value`. `object`
/// itself is not changed.
HPtr Elm_Kernel_Json_addField(HPtr key, HPtr value, HPtr object);

//===----------------------------------------------------------------------===//
// Time Module (elm/time)
//===----------------------------------------------------------------------===//

/// Returns a Task that reads the system clock each time it runs, and succeeds with `millisToPosix` applied to the
/// milliseconds since 1970-01-01 UTC.
HPtr Elm_Kernel_Time_now(HPtr millisToPosix);
/// Returns a Task that succeeds with a `Time.Zone` holding the host's current offset from UTC in minutes, daylight
/// saving included. The zone has no eras, so that offset applies to every time.
HPtr Elm_Kernel_Time_here();
/// Returns a Task that succeeds with `Name` and the host's time zone name, or, when that cannot be found, with
/// `Offset` and its current offset from UTC in minutes.
HPtr Elm_Kernel_Time_getZoneName();
/// Returns a subscription value, not a Task, holding `intervalMs` and `task`, whatever `task` is. It starts no timer:
/// the Time effect manager does that.
HPtr Elm_Kernel_Time_setInterval(double intervalMs, HPtr task);

//===----------------------------------------------------------------------===//
// Url Module (elm/url)
//===----------------------------------------------------------------------===//

/// Returns `str` with every UTF-8 byte outside `A-Za-z0-9-_.!~*'()` written as `%` and two hexadecimal digits, as
/// JavaScript's `encodeURIComponent` does, except that a lone surrogate is escaped as three bytes instead of throwing.
HPtr Elm_Kernel_Url_percentEncode(HPtr str);
/// Returns `Just` the String decoded from the percent escapes of `str`, in which a `+` stays a `+`, or Nothing. It
/// gives Nothing when a `%` is not followed by two hexadecimal digits, when the decoded bytes are not valid UTF-8, or
/// when `str` holds a lone surrogate.
HPtr Elm_Kernel_Url_percentDecode(HPtr str);

//===----------------------------------------------------------------------===//
// Http Module (elm/http)
//===----------------------------------------------------------------------===//

// Bodies, parts and expects are plain values. Only a Task from `toTask` sends anything.

/// Returns the body of a request that sends none.
HPtr Elm_Kernel_Http_emptyBody();
/// Returns the pair elm/http uses for a body, of its MIME type and content, and for a part of a multipart body, of
/// its name and content.
HPtr Elm_Kernel_Http_pair(HPtr key, HPtr value);
/// Returns a Task that sends `request` each time it runs. It succeeds or fails as the Task does that `resultToTask`
/// returns for the value of the request's expect. Killing the process cancels the request. For a request with a
/// tracker, `router` receives its progress, and the Task never finishes if `Http.cancel` withdraws the request.
HPtr Elm_Kernel_Http_toTask(HPtr router, HPtr resultToTask, HPtr request);
/// Returns an expect. `type` is the String naming the kind of body wanted, `toBody` turns the body received into the
/// one `toValue` takes, and `toValue` turns the `Response` into the request's value.
HPtr Elm_Kernel_Http_expect(HPtr type, HPtr toBody, HPtr toValue);
/// Returns a copy of the expect `expectVal` that applies `closure` to its value.
HPtr Elm_Kernel_Http_mapExpect(HPtr closure, HPtr expectVal);
/// Returns the content of a part made by `Http.bytesPart`, holding `bytes` and its MIME type.
HPtr Elm_Kernel_Http_bytesToBlob(HPtr mimeType, HPtr bytes);
/// Returns `bytes` unchanged: the body of a response wanted as Bytes is Bytes already.
HPtr Elm_Kernel_Http_toDataView(HPtr bytes);
/// Returns the content of a multipart body made of the list `parts`. `Http.pair` makes the body from it, with an
/// empty MIME type.
HPtr Elm_Kernel_Http_toFormData(HPtr parts);

//===----------------------------------------------------------------------===//
// Bytes Module (elm/bytes)
//===----------------------------------------------------------------------===//

// Each `read_*` function reads at `offset` in `bytes` and returns the pair of the offset after what was read, and the
// value. `isLE` is a Bool, True for little-endian. A read that would pass the end of the bytes, or has a negative
// offset or length, throws `Elm::BytesDecodeFailure`, so call these only below `Bytes.decode`.
//
// Each `write_*` function returns an `Encoder`, a value that describes what to write: `Bytes.encode` writes it.
// `endianness` is the Elm value `LE` or `BE`.

/// Returns the number of bytes in `bytes`. The result is that raw number, not a heap value, although its C type is
/// `HPtr`: read it with `toBits`, and never root it.
HPtr Elm_Kernel_Bytes_width(HPtr bytes);
/// Returns a Task that succeeds with `le` on a little-endian host and with `be` on a big-endian one.
HPtr Elm_Kernel_Bytes_getHostEndianness(HPtr le, HPtr be);
/// Returns the number of bytes `str` takes in UTF-8. A lone surrogate counts as 3.
int64_t Elm_Kernel_Bytes_getStringWidth(HPtr str);
/// Returns the Bytes that `encoder` describes. The process aborts when they would be more than 2^32 - 1 bytes.
HPtr Elm_Kernel_Bytes_encode(HPtr encoder);
/// Returns `Just` the value `decoder` reads from `bytes`, starting at offset 0, or Nothing when a read or
/// `Bytes.decodeFailure` throws `Elm::BytesDecodeFailure`. A `decoder` that returns an embedded constant in place of
/// a pair also gives Nothing. The `Maybe` is in the ordinary form, so compiled code calls this only where the type of the
/// result is not nullable.
HPtr Elm_Kernel_Bytes_decode(HPtr decoder, HPtr bytes);
/// Does what `Elm_Kernel_Bytes_decode` does where the type of the result is nullable: returns the value itself for `Just`,
/// and `nullWord`, the null word of that type, for Nothing. The value must be boxed. The compiler puts calls of this in
/// place of calls of `Bytes.decode`, so no Elm source names it.
HPtr Elm_Kernel_Bytes_decodeNullable(HPtr decoder, HPtr bytes, HPtr nullWord);
/// Throws `Elm::BytesDecodeFailure`. It never returns, and implements `Bytes.Decode.fail`.
HPtr Elm_Kernel_Bytes_decodeFailure();

/// Reads one byte as a signed Int.
HPtr Elm_Kernel_Bytes_read_i8(HPtr bytes, int64_t offset);
/// Reads 2 bytes as a signed Int.
HPtr Elm_Kernel_Bytes_read_i16(HPtr isLE, HPtr bytes, int64_t offset);
/// Reads 4 bytes as a signed Int.
HPtr Elm_Kernel_Bytes_read_i32(HPtr isLE, HPtr bytes, int64_t offset);
/// Reads one byte as an unsigned Int.
HPtr Elm_Kernel_Bytes_read_u8(HPtr bytes, int64_t offset);
/// Reads 2 bytes as an unsigned Int.
HPtr Elm_Kernel_Bytes_read_u16(HPtr isLE, HPtr bytes, int64_t offset);
/// Reads 4 bytes as an unsigned Int.
HPtr Elm_Kernel_Bytes_read_u32(HPtr isLE, HPtr bytes, int64_t offset);
/// Reads 4 bytes as a single-precision number, widened to a Float.
HPtr Elm_Kernel_Bytes_read_f32(HPtr isLE, HPtr bytes, int64_t offset);
/// Reads 8 bytes as a Float.
HPtr Elm_Kernel_Bytes_read_f64(HPtr isLE, HPtr bytes, int64_t offset);
/// Reads `length` bytes as Bytes, which may share storage with `bytes`.
HPtr Elm_Kernel_Bytes_read_bytes(int64_t length, HPtr bytes, int64_t offset);
/// Reads `length` bytes of UTF-8 as a String. Malformed UTF-8 also throws `Elm::BytesDecodeFailure`. A `length` of 0
/// gives `""` at any `offset`, unchecked.
HPtr Elm_Kernel_Bytes_read_string(int64_t length, HPtr bytes, int64_t offset);
/// Returns an Encoder of the low 8 bits of `value`.
HPtr Elm_Kernel_Bytes_write_i8(int64_t value);
/// Returns an Encoder of the low 16 bits of `value`.
HPtr Elm_Kernel_Bytes_write_i16(HPtr endianness, int64_t value);
/// Returns an Encoder of the low 32 bits of `value`.
HPtr Elm_Kernel_Bytes_write_i32(HPtr endianness, int64_t value);
/// Returns an Encoder of the low 8 bits of `value`.
HPtr Elm_Kernel_Bytes_write_u8(int64_t value);
/// Returns an Encoder of the low 16 bits of `value`.
HPtr Elm_Kernel_Bytes_write_u16(HPtr endianness, int64_t value);
/// Returns an Encoder of the low 32 bits of `value`.
HPtr Elm_Kernel_Bytes_write_u32(HPtr endianness, int64_t value);
/// Returns an Encoder of `value` in 4 bytes, rounded to single precision.
HPtr Elm_Kernel_Bytes_write_f32(HPtr endianness, double value);
/// Returns an Encoder of `value` in 8 bytes.
HPtr Elm_Kernel_Bytes_write_f64(HPtr endianness, double value);
/// Returns an Encoder of all of `bytes`.
HPtr Elm_Kernel_Bytes_write_bytes(HPtr bytes);
/// Returns an Encoder of `str` in UTF-8, with no length in front.
HPtr Elm_Kernel_Bytes_write_string(HPtr str);

//===----------------------------------------------------------------------===//
// File Module (elm/file)
//===----------------------------------------------------------------------===//

/// Ends the process with "File.decoder is not supported natively".
HPtr Elm_Kernel_File_decoder();
/// Ends the process with "File.name is not supported natively".
HPtr Elm_Kernel_File_name(HPtr file);
/// Ends the process with "File.mime is not supported natively".
HPtr Elm_Kernel_File_mime(HPtr file);
/// Ends the process with "File.size is not supported natively".
int64_t Elm_Kernel_File_size(HPtr file);
/// Ends the process with "File.lastModified is not supported natively".
int64_t Elm_Kernel_File_lastModified(HPtr file);
/// Ends the process with "File.toString is not supported natively".
HPtr Elm_Kernel_File_toString(HPtr file);
/// Ends the process with "File.toBytes is not supported natively".
HPtr Elm_Kernel_File_toBytes(HPtr file);
/// Ends the process with "File.toUrl is not supported natively".
HPtr Elm_Kernel_File_toUrl(HPtr file);
/// Ends the process with "File.Download.string/bytes is not supported natively".
HPtr Elm_Kernel_File_download(HPtr name, HPtr mime, HPtr content);
/// Ends the process with "File.Download.url is not supported natively".
HPtr Elm_Kernel_File_downloadUrl(HPtr name, HPtr url);
/// Ends the process with "File.Select.file is not supported natively".
HPtr Elm_Kernel_File_uploadOne(HPtr mimes);
/// Ends the process with "File.Select.files is not supported natively".
HPtr Elm_Kernel_File_uploadOneOrMore(HPtr mimes);
/// Returns `bytes` unchanged.
HPtr Elm_Kernel_File_makeBytesSafeForInternetExplorer(HPtr bytes);

//===----------------------------------------------------------------------===//
// Parser Module (elm/parser)
//===----------------------------------------------------------------------===//

// Offsets count UTF-16 code units from 0. Rows and columns are Elm's: a newline starts a new row at column 1, and any
// other Char, a surrogate pair included, moves on one column. A surrogate and the unit after it count as one Char
// whatever that unit is, even a newline.

/// Returns the offset after the Char at `offset` in `str` when `closure` returns True for it, or -2 when that Char is
/// a newline. Returns -1 when `closure` returns False or `offset` is outside `str`. A lone surrogate counts as two
/// units, so after one at the end of `str` the result is past the end.
int64_t Elm_Kernel_Parser_isSubChar(HPtr closure, int64_t offset, HPtr str);
/// Returns `(offset, row, col)` after `target` when it occurs in `str` exactly at `offset`. Otherwise the new offset
/// is -1, and the row and column are those reached when the comparison stopped, or the ones given when `offset` is
/// negative or `target` does not fit.
HPtr Elm_Kernel_Parser_isSubString(HPtr target, int64_t offset, int64_t row, int64_t col, HPtr str);
/// Returns `(index, row, col)` for the first occurrence of `target` in `str` at or after `offset`: the offset where
/// it begins, and the row and column after it. When there is none, the index is -1 and the row and column are those
/// of the end of `str`, or the ones given when `offset` is past the end. An empty `target` is found at `offset`,
/// unless `offset` is past the end. `offset` must not be negative.
HPtr Elm_Kernel_Parser_findSubString(HPtr target, int64_t offset, int64_t row, int64_t col, HPtr str);
/// Returns the offset after the ASCII decimal digits that start at `offset` in `str`, which is `offset` itself when
/// there are none. `offset` must not be negative.
int64_t Elm_Kernel_Parser_chompBase10(int64_t offset, HPtr str);
/// Returns the pair of the offset after the digits of base `base` that start at `offset` in `str`, and their value,
/// wrapped modulo 2^64 and 0 when there are none. `base` must be from 2 to 10. `offset` must not be negative.
HPtr Elm_Kernel_Parser_consumeBase(int64_t base, int64_t offset, HPtr str);
/// Returns the pair of the offset after the hexadecimal digits, of either case, that start at `offset` in `str`, and
/// their value, wrapped modulo 2^64 and 0 when there are none. `offset` must not be negative.
HPtr Elm_Kernel_Parser_consumeBase16(int64_t offset, HPtr str);
/// Returns True when the UTF-16 unit at `offset` in `str` is `code`, and False when it is not or `offset` is outside
/// `str`.
HPtr Elm_Kernel_Parser_isAsciiCode(int64_t code, int64_t offset, HPtr str);

//===----------------------------------------------------------------------===//
// Regex Module (elm/regex)
//===----------------------------------------------------------------------===//

/// Returns a Regex that matches nowhere.
HPtr Elm_Kernel_Regex_never();
/// Returns the largest Int, which as a number of matches means no limit.
int64_t Elm_Kernel_Regex_infinity();
/// Returns `Just` the Regex for `pattern`, in ECMAScript syntax without the `u` flag, or Nothing when it does not
/// compile. `options` is the record of the Bools `caseInsensitive` and `multiline`. A compiled pattern is kept until
/// the process ends, and compiling it again with the same options reuses it.
HPtr Elm_Kernel_Regex_fromStringWith(HPtr options, HPtr pattern);
/// Returns True when `regex` matches somewhere in `str`. A failure of the regex engine gives False. Allocates nothing
/// on the GC heap.
HPtr Elm_Kernel_Regex_contains(HPtr regex, HPtr str);
/// Returns the first `n` matches of `regex` in `str` as a list of `Regex.Match`, numbered from 1. An `n` of 0 gives
/// none, and a negative `n` gives all. A failure of the regex engine gives `[]`.
HPtr Elm_Kernel_Regex_findAtMost(int64_t n, HPtr regex, HPtr str);
/// Returns `str` with each of the first `n` matches of `regex` replaced by the String `closure` returns for its
/// `Regex.Match`. `closure` is called once per match, in order. An `n` of 0 replaces none, and a negative `n`
/// replaces all. A failure of the regex engine gives `str`.
HPtr Elm_Kernel_Regex_replaceAtMost(int64_t n, HPtr regex, HPtr closure, HPtr str);
/// Returns the parts of `str` between the first `n` matches of `regex`. An `n` of 0, an empty `str` or a failure of
/// the regex engine gives a list holding only `str`, and a negative `n` splits at every match.
HPtr Elm_Kernel_Regex_splitAtMost(int64_t n, HPtr regex, HPtr str);

//===----------------------------------------------------------------------===//
// Effect Manager Registration
//===----------------------------------------------------------------------===//

/// Registers the Time effect manager, which runs `Time.every` subscriptions, replacing any registered before.
/// `eco_register_all_effect_managers` says when to call it.
void eco_register_time_effect_manager();
/// Registers the Http effect manager, which runs Http commands and progress subscriptions, replacing any registered
/// before. `eco_register_all_effect_managers` says when to call it.
void eco_register_http_effect_manager();
/// Registers the Task effect manager, which runs `Task.perform` and `Task.attempt` commands, replacing any registered
/// before. `eco_register_all_effect_managers` says when to call it.
void eco_register_task_effect_manager();
/// Registers the Random effect manager, which runs `Random.generate` commands, replacing any registered before.
/// `eco_register_all_effect_managers` says when to call it.
void eco_register_random_effect_manager();
/// Registers the Time, Http, Task and Random effect managers, in that order. The call may run a collection.
///
/// Call it on the eco thread once that thread has a heap, and before `Platform.worker` runs: a manager first
/// registered after a program has started its managers receives no effects from that program.
void eco_register_all_effect_managers();

} // extern "C"

#endif // ELM_KERNEL_EXPORTS_H
