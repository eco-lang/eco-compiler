//===- DomExports.cpp - C exports of Eco.Kernel.Dom ------------------------===//
//
// `Html` and `Svg` values are opaque to Elm code: a program can build a page but cannot look inside it. The Elm module
// `Html.Dom` (`system-kernel/src/Html/Dom.elm`) opens them up, as values of its types `Node` and `Fact`, and turns them
// into HTML text. This file holds the C functions of the kernel module `Eco.Kernel.Dom`, which it is built on.
//
// A `VirtualDom.Node` is one node of a page, and `Html msg` and `Svg msg` are other names for it. A
// `VirtualDom.Attribute` is one attribute, property, style or event handler of an element. The C++ kernel of
// elm/virtual-dom builds both with the heap layout that the Elm compiler gives `Html.Dom.Node` and `Html.Dom.Fact`, so
// looking at one as the other needs no conversion. That agreement is made by hand, and `VirtualDomLayout.hpp` says what
// must change together. Nothing here checks it.
//
// The JavaScript target does not use this file. Its counterpart is `system-kernel/src/Eco/Kernel/Dom.js`, which has to
// copy a tree into `Html.Dom` values, because the nodes of elm/virtual-dom are laid out differently there.
//
//===----------------------------------------------------------------------===//

#include "eco-system/Core/Core.hpp"
#include "virtual-dom/HtmlWriter.hpp"

#include <string>

using namespace Eco::System;

extern "C" {

/// Returns `node`, a `VirtualDom.Node msg`, as an `Html.Dom.Node`. The result is the same heap word, not a copy of the
/// tree.
uint64_t Eco_Kernel_Dom_fromNode(uint64_t node) {
    ECO_KERNEL_GUARD(
        return node;
    )
}

/// Returns `fact`, a `VirtualDom.Attribute msg`, as an `Html.Dom.Fact`. The result is the same heap word, not a copy.
uint64_t Eco_Kernel_Dom_fromAttribute(uint64_t fact) {
    ECO_KERNEL_GUARD(
        return fact;
    )
}

/// Returns the HTML text of `node`, a `VirtualDom.Node msg`, as an Elm String. In a native program this is the function
/// behind `Html.Dom.htmlToString`; `Html.Dom.toString` is written in Elm. The documentation of the Elm module
/// `Html.Dom` describes the rules for what is written.
///
/// Must be called on the thread that runs Elm code. Making the String may start a garbage collection. If C++ memory
/// runs out, the process ends with a fatal error.
uint64_t Eco_Kernel_Dom_toString(uint64_t node) {
    ECO_KERNEL_GUARD(
        std::string out;
        ::Elm::Kernel::VirtualDom::writeHtml(node, out);
        // `node` is not rooted: `writeHtml` cannot start a collection, and `node` is not used after this allocation.
        return enc(alloc::allocStringFromUTF8(out));
    )
}

} // extern "C"
