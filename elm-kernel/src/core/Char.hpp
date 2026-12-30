// The case mapping functions of elm/core's `Char` module.
//
// A Char is one Unicode code point, 0 to 0x10FFFF, held in 32 bits. A lone surrogate (0xD800 to 0xDFFF) is a Char too,
// and has no case mapping. Because the value is the code point itself, converting between a Char and its code takes no
// more than a range check and a cast. Those conversions are not here but in the module's C-linkage entry points, which
// `KernelExports.h` declares.
//
// One Char can only become one Char, so these functions use Unicode's simple case mapping, which takes one code point
// to one code point without looking at context or locale. `Elm::CaseMap` in `allocator/CaseMap.hpp` defines it, and
// `String` uses the same mapping. Unicode's full mapping, which elm/core's JavaScript kernel gets from `toUpperCase`
// and `toLowerCase`, gives several code points for some characters, and there the results differ: `toUpper` of U+00DF
// (sharp s) is U+00DF, not "SS", and `toLower` of U+0130 (capital I with dot above) is a plain "i", without the
// combining dot that the full mapping adds.
#ifndef ECO_CHAR_HPP
#define ECO_CHAR_HPP

#include <cstdint>

namespace Elm::Kernel::Char {

/// Returns the Unicode simple lowercase mapping of `c`, or `c` when it has none.
char32_t toLower(char32_t c);

/// Returns the Unicode simple uppercase mapping of `c`, or `c` when it has none.
char32_t toUpper(char32_t c);

/// Returns `toLower(c)`. No locale is consulted, so language-specific rules, such as those for the Turkish and Azeri
/// "i", are not applied. In elm/core's JavaScript the locale can change the result.
char32_t toLocaleLower(char32_t c);

/// Returns `toUpper(c)`. No locale is consulted, so language-specific rules, such as those for the Turkish and Azeri
/// "i", are not applied. In elm/core's JavaScript the locale can change the result.
char32_t toLocaleUpper(char32_t c);

} // namespace Elm::Kernel::Char

#endif // ECO_CHAR_HPP
