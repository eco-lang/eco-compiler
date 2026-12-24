//===- VirtualDomExports.cpp - Elm.Kernel.VirtualDom (heap model) -----------===//
//
// A native program has no browser to hold its page, but it can still build `Html msg` and `Svg msg` values, for example
// to turn them into text. This file implements the kernel functions of elm/virtual-dom that build them.
//
// A value here is a node of a page, or a fact: an attribute, property, style or event handler of an element. Both are
// ordinary `Custom` objects on the Elm heap, with the constructors and fields that `VirtualDomLayout.hpp` describes.
// The functions keep nothing between calls, and never write to a node or fact that is already built: `mapAttribute`,
// which adds a function to an event handler, returns a new fact. `KernelExports.h` says what each function returns.
//
// Two operations treat the functions that a program gives them differently from the JavaScript of elm/virtual-dom:
//
//   - `lazy` to `lazy8` make a node there that calls the view function only when it is rendered, and not even then if
//     the function and arguments are the ones of the last render. Here the view function is called at once. The
//     compiler turns a full call of one of them into a call of `lazyThunk`, with a closure that has captured the view
//     function and then its arguments, and still needs a `()`. An Int, Float or Char is captured raw, so it need not
//     be boxed. The captures are also what a renderer would have to compare to skip a call.
//   - `mapAttribute` composes its function into the event's decoder there. Here it puts the function, called a tagger,
//     at the front of a list in the fact. The list holds the outermost tagger first, so the last one is the first to
//     apply to a message.
//
// The filters, `noScript` to `noJavaScriptOrHtmlJson`, replace a name or value that could run script. Given a String,
// they return what elm/virtual-dom 1.0.5 returns as compiled for production; its debug build puts a warning URI where
// these put `""`. `noJavaScriptOrHtmlJson` can differ for a JSON array: for example, it does not see text that is more
// than 256 arrays deep. The tests that the filters make are in `XssFilters.hpp`.
//
// An allocation on the Elm heap may run a collection, which moves objects, and so may a call of an Elm closure. An
// `HPointer` or address in a C++ variable must then be treated as stale, unless it was rooted. The functions here deal
// with that in one of four ways:
//
//   - One that builds a node or fact with a single allocation passes its arguments to `alloc::custom`, which roots
//     them while it allocates.
//   - One that allocates twice roots, with a `StackRootGuard`, each argument or field that it uses after the first
//     allocation.
//   - One that reads the characters of a String copies them into C++ memory before it allocates.
//   - `lazyThunk`, which calls Elm code, uses nothing after the call but its result.
//
//===----------------------------------------------------------------------===//

#include "../KernelExports.h"
#include "../ExportHelpers.hpp"
#include "VirtualDomLayout.hpp"
#include "XssFilters.hpp"
#include "../json/JsonRead.hpp"
#include "allocator/HeapHelpers.hpp"
#include "allocator/RuntimeExports.h"
#include "allocator/StringOps.hpp"
#include <initializer_list>
#include <string>
#include <vector>

using namespace Elm;
using namespace Elm::Kernel;
using namespace Elm::Kernel::VirtualDom;

namespace {

/// Returns the kernel word `h` as an `HPointer`. The result is not rooted.
HPointer dec(HPtr h) { return Export::decode(h.toBits()); }
/// Returns `h` as a kernel word. The result is not rooted.
HPtr enc(HPointer h) { return HPtr::fromBits(Export::encode(h)); }

/// Returns a new object of constructor `ctor` with the fields `fields`, in order, all of them boxed.
///
/// `fields` must not be empty. This may run a collection. The fields are rooted for it, but the caller's own copies of
/// them are not.
HPointer make(u16 ctor, std::initializer_list<HPointer> fields) {
    std::vector<Unboxable> v;
    v.reserve(fields.size());
    for (HPointer f : fields) {
        Unboxable u;
        u.p = f;
        v.push_back(u);
    }
    return alloc::custom(ctor, v, u64{0});
}

/// Returns a new element named `tag` in the namespace `ns`, with the facts `facts` and the children `kids`.
///
/// `ctor` must be `NODE_ELEMENT` or `NODE_KEYED_ELEMENT`, and `kids` a list of what that constructor takes. This may
/// run a collection, after which the caller's words are stale.
HPointer makeNS(u16 ctor, HPtr ns, HPtr tag, HPtr facts, HPtr kids) {
    HPointer n = dec(ns), t = dec(tag), f = dec(facts), k = dec(kids);
    Elm::StackRootGuard g(&t, &f, &k);
    // `n` needs no guard: `just` roots it, and it is not used again.
    HPointer justNs = alloc::just(alloc::boxed(n), true);
    return make(ctor, {justNs, t, f, k});
}

/// Returns a copy of the UTF-16 units of the String `s`. The copy is in C++ memory, so a collection does not affect it.
///
/// `s` may be any String word, including the constant `""` and a literal stored outside the collected heap. Nothing is
/// allocated on the Elm heap.
std::u16string toU16(HPtr s) { return StringOps::toStdU16String(Export::toPtr(s.toBits())); }

/// Returns a new String of `key` with `data-` in front. This may run a collection.
HPtr dataPrefixed(const std::u16string& key) {
    return enc(alloc::allocString(u"data-" + key));
}

} // namespace

extern "C" {

//===----------------------------------------------------------------------===//
// Nodes
//===----------------------------------------------------------------------===//

HPtr Elm_Kernel_VirtualDom_text(HPtr str) {
    return enc(make(NODE_TEXT, {dec(str)}));
}

HPtr Elm_Kernel_VirtualDom_node(HPtr tag, HPtr factList, HPtr kidList) {
    return enc(make(NODE_ELEMENT, {alloc::nothing(), dec(tag), dec(factList), dec(kidList)}));
}

HPtr Elm_Kernel_VirtualDom_nodeNS(HPtr ns, HPtr tag, HPtr factList, HPtr kidList) {
    return enc(makeNS(NODE_ELEMENT, ns, tag, factList, kidList));
}

HPtr Elm_Kernel_VirtualDom_keyedNode(HPtr tag, HPtr factList, HPtr keyedKidList) {
    return enc(make(NODE_KEYED_ELEMENT,
                    {alloc::nothing(), dec(tag), dec(factList), dec(keyedKidList)}));
}

HPtr Elm_Kernel_VirtualDom_keyedNodeNS(HPtr ns, HPtr tag, HPtr factList, HPtr keyedKidList) {
    return enc(makeNS(NODE_KEYED_ELEMENT, ns, tag, factList, keyedKidList));
}

HPtr Elm_Kernel_VirtualDom_map(HPtr closure, HPtr vnode) {
    return enc(make(NODE_MAPPED, {dec(closure), dec(vnode)}));
}

//===----------------------------------------------------------------------===//
// Facts
//===----------------------------------------------------------------------===//

HPtr Elm_Kernel_VirtualDom_attribute(HPtr key, HPtr value) {
    return enc(make(FACT_ATTRIBUTE, {dec(key), dec(value)}));
}

HPtr Elm_Kernel_VirtualDom_attributeNS(HPtr ns, HPtr key, HPtr value) {
    return enc(make(FACT_ATTRIBUTE_NS, {dec(ns), dec(key), dec(value)}));
}

HPtr Elm_Kernel_VirtualDom_property(HPtr key, HPtr value) {
    return enc(make(FACT_PROPERTY, {dec(key), dec(value)}));
}

HPtr Elm_Kernel_VirtualDom_style(HPtr key, HPtr value) {
    return enc(make(FACT_STYLE, {dec(key), dec(value)}));
}

HPtr Elm_Kernel_VirtualDom_on(HPtr event, HPtr decoder) {
    return enc(make(FACT_EVENT, {dec(event), dec(decoder), alloc::listNil()}));
}

HPtr Elm_Kernel_VirtualDom_mapAttribute(HPtr closure, HPtr fact) {
    void* p = Export::toPtr(fact.toBits());
    if (p == nullptr || alloc::getTag(p) != Tag_Custom ||
        static_cast<Custom*>(p)->ctor != FACT_EVENT) {
        return fact;
    }
    Custom* ev = static_cast<Custom*>(p);
    HPointer name = ev->values[EV_NAME].p;
    HPointer handler = ev->values[EV_HANDLER].p;
    HPointer taggers = ev->values[EV_TAGGERS].p;
    HPointer f = dec(closure);
    // `cons` may collect, which would leave `ev` stale, so every field was read first.
    Elm::StackRootGuard g({&name, &handler, &taggers, &f});
    HPointer consed = alloc::cons(alloc::boxed(f), taggers, true);
    return enc(make(FACT_EVENT, {name, handler, consed}));
}

//===----------------------------------------------------------------------===//
// Lazy
//===----------------------------------------------------------------------===//

HPtr Elm_Kernel_VirtualDom_lazyThunk(HPtr thunk) {
    uint64_t unit = Export::encode(alloc::unit());
    return eco_apply_closure(thunk, &unit, 1);
}

//===----------------------------------------------------------------------===//
// XSS filters
//===----------------------------------------------------------------------===//

HPtr Elm_Kernel_VirtualDom_noScript(HPtr tag) {
    return Xss::isScriptTag(toU16(tag)) ? enc(alloc::allocStringFromUTF8("p")) : tag;
}

HPtr Elm_Kernel_VirtualDom_noOnOrFormAction(HPtr key) {
    std::u16string k = toU16(key);
    return Xss::isOnOrFormAction(k) ? dataPrefixed(k) : key;
}

HPtr Elm_Kernel_VirtualDom_noInnerHtmlOrFormAction(HPtr key) {
    std::u16string k = toU16(key);
    return Xss::isInnerHtmlOrFormAction(k) ? dataPrefixed(k) : key;
}

HPtr Elm_Kernel_VirtualDom_noJavaScriptUri(HPtr value) {
    return Xss::isJavaScriptUri(toU16(value)) ? enc(alloc::emptyString()) : value;
}

HPtr Elm_Kernel_VirtualDom_noJavaScriptOrHtmlUri(HPtr value) {
    return Xss::isJavaScriptOrHtmlUri(toU16(value)) ? enc(alloc::emptyString()) : value;
}

HPtr Elm_Kernel_VirtualDom_noJavaScriptOrHtmlJson(HPtr value) {
    std::u16string s;
    if (!JsonRead::jsToString(value.toBits(), s) || !Xss::isJavaScriptOrHtmlUri(s)) return value;
    // `Json.Encode.string ""`. A String is its own JSON value, so `wrap` returns it unchanged.
    return Elm_Kernel_Json_wrap(enc(alloc::emptyString()));
}

} // extern "C"
