// Some tag names, attribute and property names, and URIs can make a browser run script. elm/virtual-dom 1.0.5 looks
// for them with tests written in JavaScript, and a program that uses the C++ kernels needs the same answers. These
// are those tests, written by hand so that no regular expression engine is needed.
//
// Each test is a predicate on UTF-16 text. It only reports a match: what replaces the text is the caller's decision.
// Nothing here reads or allocates on the Elm heap. `isJsSpace` and `looseMatch` are helpers that the URI tests share.
//
// Four of the tests stand for a regular expression of elm/virtual-dom. In the order below, its source calls them
// `_VirtualDom_RE_script`, `_VirtualDom_RE_on_formAction`, `_VirtualDom_RE_js` and `_VirtualDom_RE_js_html`:
//
//   isScriptTag            /^script$/i
//   isOnOrFormAction       /^(on|formAction$)/i
//   isJavaScriptUri        /^\s*j\s*a\s*v\s*a\s*s\s*c\s*r\s*i\s*p\s*t\s*:/i
//   isJavaScriptOrHtmlUri  the same, or /^\s*d\s*a\s*t\s*a\s*:\s*t\s*e\s*x\s*t\s*\/\s*h\s*t\s*m\s*l\s*(,|;)/i
//
// The fifth, `isInnerHtmlOrFormAction`, is a comparison with three strings in which case matters.
//
// Two rules of JavaScript decide what the expressions match. `\s` is the set of characters that `isJsSpace` accepts,
// which is wider than ASCII white space. The flag `i`, used without `u`, never makes a non-ASCII character equal to an
// ASCII one, so in these patterns only the ASCII letters have two cases: U+017F, the long s, does not match `s`.

#ifndef ECO_XSSFILTERS_H
#define ECO_XSSFILTERS_H

#include <string>

namespace Elm::Kernel::Xss {

/// Returns whether the UTF-16 unit `c` is a character that `\s` matches in a JavaScript regular expression: U+0009 to
/// U+000D, U+0020, U+00A0, U+1680, U+2000 to U+200A, U+2028, U+2029, U+202F, U+205F, U+3000 or U+FEFF.
bool isJsSpace(char16_t c);

/// Matches `pattern` against the text of `s` that starts at index `i`, and returns the index just past the match, or
/// `std::u16string::npos` if there is none.
///
/// Any run of `isJsSpace` characters in `s` is skipped before each character of `pattern`, but not after the last one.
/// ASCII letters match in either case; any other character must be equal.
///
/// `pattern` must be a null-terminated ASCII string and must not be null. A white-space character in it never
/// matches, because those of `s` have been skipped by then.
size_t looseMatch(const std::u16string& s, size_t i, const char* pattern);

/// Returns whether `s` is `script`, in any mix of ASCII cases.
bool isScriptTag(const std::u16string& s);

/// Returns whether `s` starts with `on` or is `formaction`, in any mix of ASCII cases.
///
/// Every name that starts with `on` matches, whether or not it is the name of an event handler.
bool isOnOrFormAction(const std::u16string& s);

/// Returns whether `s` is exactly `innerHTML`, `outerHTML` or `formAction`. Case matters: `innerhtml` does not match.
bool isInnerHtmlOrFormAction(const std::u16string& s);

/// Returns whether `s` starts with `javascript:`, in any mix of ASCII cases and with any number of `isJsSpace`
/// characters before each character.
bool isJavaScriptUri(const std::u16string& s);

/// Returns whether `isJavaScriptUri` accepts `s`, or `s` starts with `data:text/html` followed by `,` or `;`. The same
/// freedom of case and spaces applies to the second form, including spaces before the `,` or `;`.
bool isJavaScriptOrHtmlUri(const std::u16string& s);

} // namespace Elm::Kernel::Xss

#endif // ECO_XSSFILTERS_H
