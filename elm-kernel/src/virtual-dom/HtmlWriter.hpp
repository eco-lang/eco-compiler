//===- HtmlWriter.hpp - HTML serialization of native VirtualDom values ------===//
//
// A native program sometimes needs a page, an `Html msg` or `Svg msg` value, as HTML text at a moment when no garbage
// collection may happen, because C++ code is holding raw addresses of Elm objects. This component writes that text.
//
// Such a value is a tree of heap objects, which Elm code sees as an `Html.Dom.Node` and whose layout
// `VirtualDomLayout.hpp` gives. An allocation on the Elm heap, or a call of Elm code, may start a collection that moves
// those objects. Reading the tree needs neither, so `writeHtml` does neither.
//
// The same rules are also written in Elm, as `Html.Dom.toString` in `system-kernel/src/Html/Dom.elm`, and in Java, in
// `elm-kernel/jvm/src/eco/kernel/elm/html/HtmlWriter.java`. All three must give the same text for the same tree, so a
// change to the rules in one must be made in the others. The documentation of the module `Html.Dom` describes the rules
// for its users.
//
// Writing is not filtering. Text and attribute values are escaped, except that in the text nodes directly inside an
// HTML `style` element only `</` is changed. A tag or attribute name that is empty, or contains a character such as a
// space or `>`, is left out. But nothing here looks for names or URIs that make a browser run script. `XssFilters.hpp`
// has tests for those, which functions of the Elm modules `VirtualDom` and `Html.Attributes` apply when they build a
// value.
//
// This header includes only standard headers, because eco/system code outside elm-kernel includes it, as
// "virtual-dom/HtmlWriter.hpp". Do not spell out a C symbol of eco/system in elm-kernel, even in a comment:
// `check-kernel-homes.sh` would read it as a kernel module of elm-kernel.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_HTMLWRITER_H
#define ECO_HTMLWRITER_H

#include <cstdint>
#include <string>

namespace Elm::Kernel::VirtualDom {

/// Appends the HTML text of the node `nodeBits` to `out`, as UTF-8, except that a lone surrogate in a String is written
/// as three bytes that are not valid UTF-8. What `out` already holds is kept.
///
/// `nodeBits` is the word of an `Html.Dom.Node`. A word that does not refer to a `Custom` object, or refers to one
/// whose constructor index is not a node's, adds nothing, whether it is `nodeBits` itself or a child. The fields of a
/// node or a fact must have the types that `Html.Dom` declares, which is not checked.
///
/// An element whose tag is empty, or contains an ASCII control character, a space, `"`, `'`, `<`, `>` or `/`, is
/// replaced by its children. An attribute whose name is empty, or contains one of those or `=`, is left out. Event
/// handlers are not written, and no `<!DOCTYPE html>` is added.
///
/// The function does not allocate on the Elm heap or call Elm code. On the thread that runs Elm code, words and
/// addresses that the caller holds are therefore still good when it returns. It must not run on another thread, where
/// a collection could move the tree during the walk.
///
/// The depth of the C++ call stack does not grow with the depth of the tree. `std::bad_alloc` is thrown if C++ memory
/// runs out, and `out` may then hold part of the text.
void writeHtml(uint64_t nodeBits, std::string& out);

} // namespace Elm::Kernel::VirtualDom

#endif // ECO_HTMLWRITER_H
