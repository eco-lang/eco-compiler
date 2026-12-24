// The native kernel of elm/virtual-dom builds pages as heap objects, and C++ code turns them into HTML text. Mistakes
// there are easy to miss: a wrong constructor index or a lost root shows only when something reads the value later, and
// a gap in a filter lets a page carry script. These tests build values with the kernel functions and read them back.
//
// A node is a text, an element, or another node wrapped by `Html.map`. A fact is an attribute, property, style or event
// handler of an element. `VirtualDomLayout.hpp` describes both.
//
// Fixture: a `Tree` roots what a test builds, because a kernel call may run a collection, and a test names each value
// by its index there. Builders such as `node`, `attribute` and `property` make the kernel calls that functions of
// elm/html 1.0.0 and elm/virtual-dom 1.0.3 make. Some of those functions pass a name or value through a *filter*, a
// kernel function that replaces what could run script. `attribute` and `property` always do, `node` only when asked,
// and the other builders do not.
//
// What the tests establish:
//
// - J1, J2: `JsonRead` gives the expected kind for values made by the encoder kernels and by the JSON parser, and the
//   content for most of them. It lists the elements of an array in order, and does so for a sample of one with
//   200,000 elements, and `jsToString` gives the expected text for one array of each origin.
// - X1: the predicates of `XssFilters.hpp` accept and reject the names and URIs listed in the test.
// - V1: the kernel's nodes and facts have the expected constructor index, number of fields and boxed fields, and some
//   of the fields hold what was given.
// - V2: `nodeNS` and `keyedNodeNS` give elements with the expected HTML, and `mapAttribute` an event with the expected
//   name, when garbage is allocated around the calls.
// - V3: `lazyThunk` runs thunks of 1 to 8 captured arguments at once.
// - V4: each filter kernel returns the expected replacement for a match, and all but `noOnOrFormAction` and
//   `noInnerHtmlOrFormAction` are also shown to return the very word they were given when nothing matches.
// - V5: some of the kernels accept Strings that lie outside the heap, and the HTML writer accepts them as a tag, as the
//   name and value of an attribute, and as a text.
// - V6: 26 small pages give exactly the expected HTML.
// - V7: in the HTML of 10,000 pseudo-random pages, the text after a `<`, and after a `/` that follows it, up to the
//   next space or `>` contains none of a set of bad characters.
// - V8: a lone surrogate in a text node is written as three bytes.
//
// Among what is not tested:
//
// - That the constants of `VirtualDomLayout.hpp` agree with the Elm types in `Html.Dom`. The kernels and these tests
//   use the same constants, so a wrong constructor index would pass here.
// - That a collection really ran inside a constructor in V2.
// - Attribute names, attribute values and text in the pages of V7, except after a `<` that was left in one of them.
// - The order of an event's taggers.

#include "VirtualDomKernelTest.hpp"
#include "../../runtime/src/allocator/Heap.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/RootedSlots.hpp"
#include "../../runtime/src/allocator/RuntimeExports.h"
#include "../../runtime/src/allocator/StringOps.hpp"
#include "../../elm-kernel/src/KernelExports.h"
#include "../../elm-kernel/src/ExportHelpers.hpp"
#include "../../elm-kernel/src/json/JsonRead.hpp"
#include "../../elm-kernel/src/virtual-dom/HtmlWriter.hpp"
#include "../../elm-kernel/src/virtual-dom/VirtualDomLayout.hpp"
#include "../../elm-kernel/src/virtual-dom/XssFilters.hpp"
#include "../allocator/TestHelpers.hpp"
#include "../TestSuite.hpp"
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

using namespace Elm;
namespace Ex = Elm::Kernel::Export;
namespace JR = Elm::Kernel::JsonRead;
namespace Xss = Elm::Kernel::Xss;
namespace VD = Elm::Kernel::VirtualDom;

namespace {

// ---- Helpers ---------------------------------------------------------------

/// The values that one test has built, all of them roots for as long as the `Tree` lives.
///
/// A value is named by its index, which stays good when a collection moves the value. The words that `operator[]` and
/// `bits` return are not rooted, and are stale after the next call that may collect. `alloc::RootedSlots` gives the
/// rules on threads and nesting. The heap must not be reset while a `Tree` exists.
struct Tree {
    alloc::RootedSlots slots{256};
    /// Roots `h`, which must be current, and returns its index.
    size_t keep(HPtr h) {
        slots.push(h.toHPointer());
        return slots.size() - 1;
    }
    /// Returns the current word of value `i`.
    HPtr operator[](size_t i) { return HPtr::fromHPointer(slots[i]); }
    /// Returns the bits of the current word of value `i`.
    uint64_t bits(size_t i) { return (*this)[i].toBits(); }
};

/// Adds the String whose UTF-8 text is `utf8` to `t` and returns its index.
size_t str(Tree& t, const std::string& utf8) {
    return t.keep(HPtr::fromHPointer(alloc::allocStringFromUTF8(utf8)));
}

/// Adds the String whose UTF-16 units are `s` to `t` and returns its index. Lone surrogates are allowed.
size_t u16str(Tree& t, const std::u16string& s) {
    return t.keep(HPtr::fromHPointer(alloc::allocString(s)));
}

/// Adds the list of the values of `t` at the indices `items`, in that order, to `t` and returns its index.
size_t list(Tree& t, const std::vector<size_t>& items) {
    std::vector<HPointer> elems;
    elems.reserve(items.size());
    for (size_t i : items) elems.push_back(t.slots[i]);
    // `elems` is not rooted, but nothing collects before `listFromPointers` roots a copy of it.
    return t.keep(HPtr::fromHPointer(alloc::listFromPointers(elems)));
}

/// Returns the text of the String whose word is `bits`, as UTF-8. The constant `""` gives an empty string.
std::string utf8Of(uint64_t bits) { return StringOps::toStdString(Ex::toPtr(bits)); }

/// Returns the HTML that `writeHtml` gives for the node at index `node`.
std::string html(Tree& t, size_t node) {
    std::string out;
    VD::writeHtml(t.bits(node), out);
    return out;
}

/// Fails the test, with a message that starts with `name`, unless the HTML of the node at index `node` is `want`.
void expectHtml(Tree& t, size_t node, const std::string& want, const char* name) {
    std::string got = html(t, node);
    if (got != want) TEST_FAIL(std::string(name) + ": got `" + got + "`, want `" + want + "`");
}

// ---- Closures used by the tests --------------------------------------------

/// Returns its one argument, as the evaluator of an identity function.
void* identityEvaluator(void* args[]) { return args[0]; }

/// Returns a new closure of one argument that returns it. The result is not rooted. This may run a collection.
HPtr identityClosure() {
    return eco_alloc_closure_fn(reinterpret_cast<void*>(&identityEvaluator), 1, 0);
}

/// Returns a text node of the last argument before `()`, as the evaluator of a thunk given to `lazyThunk`.
///
/// `N` is the number of arguments, `()` included, and must be at least 2. The thunk that the compiler makes also
/// captures the view function; this one stands for the view function as well. It allocates garbage after making the
/// node, so a collection may run inside the call.
template <int N>
void* thunkEvaluator(void* args[]) {
    HPtr last = HPtr::fromBits(reinterpret_cast<uint64_t>(args[N - 2]));
    HPointer r = Elm_Kernel_VirtualDom_text(last).toHPointer();
    {
        Elm::StackRootGuard g(&r);
        allocateGarbageInts(Allocator::instance(), 2000);
    }
    return reinterpret_cast<void*>(HPtr::fromHPointer(r).toBits());
}

// ---- Builders of nodes and facts -------------------------------------------
//
// Each adds what it builds to `t` and returns its index. Arguments of type `size_t` are indices in `t` too.

/// Builds a text node, as `Html.text` does.
size_t text(Tree& t, const std::string& s) {
    size_t sx = str(t, s);
    return t.keep(Elm_Kernel_VirtualDom_text(t[sx]));
}

/// Builds an element with no namespace. If `filtered` is set, `tag` goes through `noScript`, as in `VirtualDom.node`.
/// Otherwise it does not, as in `Html.div` and its like, whose tags are fixed.
size_t node(Tree& t, const std::string& tag, const std::vector<size_t>& facts,
            const std::vector<size_t>& kids, bool filtered = false) {
    size_t tg = str(t, tag);
    if (filtered) tg = t.keep(Elm_Kernel_VirtualDom_noScript(t[tg]));
    size_t fl = list(t, facts);
    size_t kl = list(t, kids);
    return t.keep(Elm_Kernel_VirtualDom_node(t[tg], t[fl], t[kl]));
}

/// Builds an element in the namespace `ns`. `tag` is not filtered, although `VirtualDom.nodeNS` filters it.
size_t nodeNS(Tree& t, const std::string& ns, const std::string& tag,
              const std::vector<size_t>& facts, const std::vector<size_t>& kids) {
    size_t n = str(t, ns);
    size_t tg = str(t, tag);
    size_t fl = list(t, facts);
    size_t kl = list(t, kids);
    return t.keep(Elm_Kernel_VirtualDom_nodeNS(t[n], t[tg], t[fl], t[kl]));
}

/// Builds an element with no namespace whose children are pairs of a key and a node, as `Html.Keyed.node` does, except
/// that `tag` is not filtered.
size_t keyed(Tree& t, const std::string& tag, const std::vector<size_t>& facts,
             const std::vector<std::pair<std::string, size_t>>& kids) {
    std::vector<size_t> pairs;
    for (const auto& kv : kids) {
        size_t k = str(t, kv.first);
        HPointer kh = t.slots[k];
        HPointer nh = t.slots[kv.second];
        pairs.push_back(t.keep(HPtr::fromHPointer(alloc::tuple2(alloc::boxed(kh), alloc::boxed(nh), 0))));
    }
    size_t tg = str(t, tag);
    size_t fl = list(t, facts);
    size_t kl = list(t, pairs);
    return t.keep(Elm_Kernel_VirtualDom_keyedNode(t[tg], t[fl], t[kl]));
}

/// Builds an attribute as `VirtualDom.attribute` does, with the filters it applies to the name and to the value.
size_t attribute(Tree& t, const std::string& k, const std::string& v) {
    size_t kk = str(t, k);
    kk = t.keep(Elm_Kernel_VirtualDom_noOnOrFormAction(t[kk]));
    size_t vv = str(t, v);
    vv = t.keep(Elm_Kernel_VirtualDom_noJavaScriptOrHtmlUri(t[vv]));
    return t.keep(Elm_Kernel_VirtualDom_attribute(t[kk], t[vv]));
}

/// Builds a property from the JSON value at index `json`, as `VirtualDom.property` does, with the filters it applies to
/// the name and to the value.
size_t property(Tree& t, const std::string& k, size_t json) {
    size_t kk = str(t, k);
    kk = t.keep(Elm_Kernel_VirtualDom_noInnerHtmlOrFormAction(t[kk]));
    size_t vv = t.keep(Elm_Kernel_VirtualDom_noJavaScriptOrHtmlJson(t[json]));
    return t.keep(Elm_Kernel_VirtualDom_property(t[kk], t[vv]));
}

/// Builds the JSON value of the string `s`, as `Json.Encode.string` does.
size_t jsonString(Tree& t, const std::string& s) {
    size_t sx = str(t, s);
    return t.keep(Elm_Kernel_Json_wrap(t[sx]));
}

/// Builds the JSON value of `b`, as `Json.Encode.bool` does.
size_t jsonBool(Tree& t, bool b) {
    return t.keep(Elm_Kernel_Json_wrap(HPtr::fromBits(Ex::encodeBoxedBool(b))));
}

/// Builds a property from the value at index `valueStr`, which is a String or a finished JSON value. Given a String, it
/// does what `Html.Attributes.stringProperty` does. Nothing is filtered.
size_t stringProperty(Tree& t, const std::string& k, size_t valueStr) {
    size_t kk = str(t, k);
    size_t vv = t.keep(Elm_Kernel_Json_wrap(t[valueStr]));
    return t.keep(Elm_Kernel_VirtualDom_property(t[kk], t[vv]));
}

/// Builds a property as `stringProperty` does, from the text `v`.
size_t stringProp(Tree& t, const std::string& k, const std::string& v) {
    return stringProperty(t, k, str(t, v));
}

/// Builds a property as `Html.Attributes.boolProperty` does. Nothing is filtered.
size_t boolProp(Tree& t, const std::string& k, bool b) {
    size_t kk = str(t, k);
    size_t vv = jsonBool(t, b);
    return t.keep(Elm_Kernel_VirtualDom_property(t[kk], t[vv]));
}

/// Builds a style as `Html.Attributes.style` does. Nothing is filtered.
size_t style(Tree& t, const std::string& k, const std::string& v) {
    size_t kk = str(t, k);
    size_t vv = str(t, v);
    return t.keep(Elm_Kernel_VirtualDom_style(t[kk], t[vv]));
}

/// Builds the JSON array of the JSON values at the indices `encoded`, as `Json.Encode.list identity` does.
size_t jsonList(Tree& t, const std::vector<size_t>& encoded) {
    size_t f = t.keep(identityClosure());
    size_t arr = t.keep(Elm_Kernel_Json_emptyArray());
    for (size_t e : encoded) arr = t.keep(Elm_Kernel_Json_addEntry(t[f], t[e], t[arr]));
    // Until `wrap` has run, `arr` is an unfinished chain of entries, not a JSON value.
    return t.keep(Elm_Kernel_Json_wrap(t[arr]));
}

/// Returns the address of the `Custom` object at index `i`, and fails the test if the value there is not one. The
/// address is stale after the next call that may collect.
Custom* resolveCustom(Tree& t, size_t i) {
    void* p = Ex::toPtr(t.bits(i));
    TEST_ASSERT(p != nullptr);
    TEST_ASSERT(static_cast<Header*>(p)->tag == Tag_Custom);
    return static_cast<Custom*>(p);
}

/// Fails the test unless `c` has the constructor index `ctor` and `size` fields, all of them boxed.
void expectCustom(Custom* c, u16 ctor, u32 size) {
    TEST_ASSERT(c->ctor == ctor);
    TEST_ASSERT(c->header.size == size);
    for (u32 i = 0; i < size; ++i) TEST_ASSERT(customSlotKind(c, i) == 0);
}

// ---- J1, J2: JsonRead ------------------------------------------------------

/// Checks `JsonRead` on values made by the encoder kernels: the kind and content that `view` gives for strings, Bools
/// and numbers, and the kind for null and an empty object. For an array of three elements it checks their number and
/// kinds, in order, and the text from `jsToString`.
void test_jsonread_encoder_forms() {
    initAllocator();
    Tree t;
    size_t s = jsonString(t, "abc");
    JR::View v = JR::view(t.bits(s));
    TEST_ASSERT(v.kind == JR::Kind::String);
    TEST_ASSERT(StringOps::toStdString(v.string) == "abc");

    size_t empty = t.keep(Elm_Kernel_Json_wrap(HPtr::fromHPointer(alloc::emptyString())));
    v = JR::view(t.bits(empty));
    TEST_ASSERT(v.kind == JR::Kind::String);
    TEST_ASSERT(v.string == nullptr);

    v = JR::view(t.bits(jsonBool(t, true)));
    TEST_ASSERT(v.kind == JR::Kind::Bool && v.boolean);
    v = JR::view(t.bits(jsonBool(t, false)));
    TEST_ASSERT(v.kind == JR::Kind::Bool && !v.boolean);

    v = JR::view(Elm_Kernel_Json_wrap_Int(-7).toBits());
    TEST_ASSERT(v.kind == JR::Kind::Number && v.number == -7.0);
    v = JR::view(Elm_Kernel_Json_wrap_Float(2.5).toBits());
    TEST_ASSERT(v.kind == JR::Kind::Number && v.number == 2.5);
    v = JR::view(Elm_Kernel_Json_encodeNull().toBits());
    TEST_ASSERT(v.kind == JR::Kind::Null);
    v = JR::view(Elm_Kernel_Json_wrap(Elm_Kernel_Json_emptyObject()).toBits());
    TEST_ASSERT(v.kind == JR::Kind::Object);

    size_t a = jsonString(t, "a");
    size_t b = t.keep(Elm_Kernel_Json_wrap_Int(2));
    size_t c = jsonBool(t, true);
    size_t arr = jsonList(t, {a, b, c});
    v = JR::view(t.bits(arr));
    TEST_ASSERT(v.kind == JR::Kind::Array);
    std::vector<uint64_t> elems;
    JR::arrayElements(v, elems);
    TEST_ASSERT(elems.size() == 3);
    TEST_ASSERT(JR::view(elems[0]).kind == JR::Kind::String);
    TEST_ASSERT(JR::view(elems[1]).kind == JR::Kind::Number);
    TEST_ASSERT(JR::view(elems[2]).kind == JR::Kind::Bool);
    std::u16string js;
    TEST_ASSERT(JR::jsToString(t.bits(arr), js));
    TEST_ASSERT(js == u"a,2,true");
}

/// Returns the `Json.Value` that `Json.Decode.decodeString Json.Decode.value` gives for `text`, and fails the test if
/// the result is not `Ok`. The word is not rooted.
HPtr decodeJson(Tree& t, const std::string& text) {
    size_t s = str(t, text);
    HPtr result = Elm_Kernel_Json_runOnString(Elm_Kernel_Json_decodeValue(), t[s]);
    Custom* r = static_cast<Custom*>(Ex::toPtr(result.toBits()));
    TEST_ASSERT(r != nullptr && r->ctor == 0);   // Ok
    return HPtr::fromHPointer(r->values[0].p);
}

/// Checks `JsonRead` on parsed values: the kinds of the elements of a mixed array, two of its numbers and its text
/// from `jsToString`; the kinds of `null`, `false` and a string; and, for an array of 200,000 numbers, the element
/// count, about one number in 10,000, and the last number.
void test_jsonread_decoded_forms() {
    initAllocator();
    Tree t;
    size_t d = t.keep(decodeJson(t, "[1,\"a\",[null,true],{\"k\":1},2.5]"));
    JR::View v = JR::view(t.bits(d));
    TEST_ASSERT(v.kind == JR::Kind::Array);
    std::vector<uint64_t> elems;
    JR::arrayElements(v, elems);
    TEST_ASSERT(elems.size() == 5);
    TEST_ASSERT(JR::view(elems[0]).kind == JR::Kind::Number && JR::view(elems[0]).number == 1.0);
    TEST_ASSERT(JR::view(elems[1]).kind == JR::Kind::String);
    TEST_ASSERT(JR::view(elems[2]).kind == JR::Kind::Array);
    TEST_ASSERT(JR::view(elems[3]).kind == JR::Kind::Object);
    TEST_ASSERT(JR::view(elems[4]).number == 2.5);
    std::u16string js;
    TEST_ASSERT(JR::jsToString(t.bits(d), js));
    TEST_ASSERT(js == u"1,a,,true,[object Object],2.5");

    v = JR::view(decodeJson(t, "null").toBits());
    TEST_ASSERT(v.kind == JR::Kind::Null);
    v = JR::view(decodeJson(t, "false").toBits());
    TEST_ASSERT(v.kind == JR::Kind::Bool && !v.boolean);
    v = JR::view(decodeJson(t, "\"x\"").toBits());
    TEST_ASSERT(v.kind == JR::Kind::String);

    // An array this long does not fit in one array object, so it is stored in chunks.
    std::string big = "[";
    const int n = 200000;
    for (int i = 0; i < n; ++i) {
        if (i) big += ",";
        big += std::to_string(i);
    }
    big += "]";
    size_t bd = t.keep(decodeJson(t, big));
    elems.clear();
    JR::arrayElements(JR::view(t.bits(bd)), elems);
    TEST_ASSERT(elems.size() == static_cast<size_t>(n));
    for (int i = 0; i < n; i += 9973) TEST_ASSERT(JR::view(elems[i]).number == static_cast<double>(i));
    TEST_ASSERT(JR::view(elems[n - 1]).number == static_cast<double>(n - 1));
}

// ---- X1: the predicates behind the filters ---------------------------------

/// Checks the five predicates of `XssFilters.hpp` against names and URIs that must match and others that must not.
///
/// The `javascript:` URIs vary in case and have white space before and inside the scheme, some of it not ASCII. The
/// rows that must not match include a tag spelled with the long s, U+017F. This test does not use the heap.
void test_xss_truth_table() {
    for (auto s : {u"script", u"SCRIPT", u"ScRiPt"}) TEST_ASSERT(Xss::isScriptTag(s));
    for (auto s : {u"script ", u"scripts", u"ſcript", u""}) TEST_ASSERT(!Xss::isScriptTag(s));
    for (auto s : {u"onclick", u"ONLOAD", u"on", u"formAction", u"FORMACTION"})
        TEST_ASSERT(Xss::isOnOrFormAction(s));
    for (auto s : {u"x onclick", u"formActions", u"data-on", u"o"}) TEST_ASSERT(!Xss::isOnOrFormAction(s));
    for (auto s : {u"innerHTML", u"outerHTML", u"formAction"}) TEST_ASSERT(Xss::isInnerHtmlOrFormAction(s));
    for (auto s : {u"innerhtml", u"InnerHTML"}) TEST_ASSERT(!Xss::isInnerHtmlOrFormAction(s));

    std::vector<std::u16string> js = {u"javascript:x", u"  JaVaScRiPt:", u"\tjava\tscript:",
                                      u" javascript:", u" j a v a s c r i p t :",
                                      u"　java script:"};
    for (auto& s : js) TEST_ASSERT(Xss::isJavaScriptUri(s));
    for (auto s : {u"javascript", u"java-script:", u"xjavascript:", u"https://x"})
        TEST_ASSERT(!Xss::isJavaScriptUri(s));
    for (auto& s : js) TEST_ASSERT(Xss::isJavaScriptOrHtmlUri(s));
    for (auto s : {u"data:text/html,", u"DATA : text / HTML ;", u"  data:text/html ,x"})
        TEST_ASSERT(Xss::isJavaScriptOrHtmlUri(s));
    for (auto s : {u"data:text/html", u"data:text/plain,", u"data:text/htmlx,"})
        TEST_ASSERT(!Xss::isJavaScriptOrHtmlUri(s));
}

// ---- V4: the filter kernels ------------------------------------------------

/// Checks what the filter kernels return: a replacement for text that matches, and for the text that does not match
/// in the cases below, the very word that was given. No case gives `noOnOrFormAction` or `noInnerHtmlOrFormAction` a
/// name that does not match.
///
/// `noJavaScriptOrHtmlJson` judges an array by its JavaScript text, the elements joined by commas. The test gives it
/// four arrays. One that holds a single bad string, and one that holds such an array, match. `[null, "javascript:x"]`
/// and `["java", "script:"]` do not, because of the comma.
void test_filter_exports() {
    initAllocator();
    Tree t;
    size_t div = str(t, "div");
    TEST_ASSERT(Elm_Kernel_VirtualDom_noScript(t[div]).toBits() == t.bits(div));
    size_t scr = str(t, "SCRIPT");
    TEST_ASSERT(utf8Of(Elm_Kernel_VirtualDom_noScript(t[scr]).toBits()) == "p");
    size_t onc = str(t, "onClick");
    TEST_ASSERT(utf8Of(Elm_Kernel_VirtualDom_noOnOrFormAction(t[onc]).toBits()) == "data-onClick");
    size_t ih = str(t, "innerHTML");
    TEST_ASSERT(utf8Of(Elm_Kernel_VirtualDom_noInnerHtmlOrFormAction(t[ih]).toBits()) == "data-innerHTML");
    size_t ok = str(t, "https://x");
    TEST_ASSERT(Elm_Kernel_VirtualDom_noJavaScriptUri(t[ok]).toBits() == t.bits(ok));
    TEST_ASSERT(Elm_Kernel_VirtualDom_noJavaScriptOrHtmlUri(t[ok]).toBits() == t.bits(ok));
    size_t bad = str(t, " javascript:alert(1)");
    TEST_ASSERT(utf8Of(Elm_Kernel_VirtualDom_noJavaScriptUri(t[bad]).toBits()).empty());
    size_t html = str(t, "data:text/html;base64,");
    TEST_ASSERT(utf8Of(Elm_Kernel_VirtualDom_noJavaScriptOrHtmlUri(t[html]).toBits()).empty());
    TEST_ASSERT(Elm_Kernel_VirtualDom_noJavaScriptUri(t[html]).toBits() == t.bits(html));

    // Whether `noJavaScriptOrHtmlJson` replaces the JSON value at index `value`. A replacement that is not the JSON
    // string "" fails the test.
    auto replaced = [&](size_t value) {
        HPtr r = Elm_Kernel_VirtualDom_noJavaScriptOrHtmlJson(t[value]);
        if (r.toBits() == t.bits(value)) return false;
        JR::View v = JR::view(r.toBits());
        TEST_ASSERT(v.kind == JR::Kind::String && v.string == nullptr);
        return true;
    };
    TEST_ASSERT(replaced(jsonString(t, "javascript:x")));
    TEST_ASSERT(replaced(jsonList(t, {jsonString(t, "javascript:x")})));
    TEST_ASSERT(replaced(jsonList(t, {jsonList(t, {jsonString(t, "data:text/html;")})})));
    TEST_ASSERT(replaced(jsonString(t, std::string(100, ' ') + "javascript:")));
    TEST_ASSERT(!replaced(t.keep(Elm_Kernel_Json_wrap_Int(1))));
    TEST_ASSERT(!replaced(t.keep(Elm_Kernel_Json_emptyObject())));
    TEST_ASSERT(!replaced(jsonList(t, {t.keep(Elm_Kernel_Json_encodeNull()), jsonString(t, "javascript:x")})));
    TEST_ASSERT(!replaced(jsonList(t, {jsonString(t, "java"), jsonString(t, "script:")})));
    TEST_ASSERT(!replaced(jsonString(t, "https://x")));
}

// ---- V1: the layout of nodes and facts -------------------------------------

/// Checks the constructor index, the number of fields and the boxing of one value of each node and fact constructor,
/// and the content of some fields.
///
/// The content checked is the text of a text node, the name and value of an attribute, the namespace and tag of an
/// element, and the empty tagger list of an event. A tagger is a function that `Html.Attributes.map` adds to an event.
/// `mapAttribute` must give an event with one tagger, and return an attribute as the same word.
void test_layout() {
    initAllocator();
    Tree t;
    size_t tx = text(t, "hi");
    Custom* c = resolveCustom(t, tx);
    expectCustom(c, VD::NODE_TEXT, 1);
    TEST_ASSERT(utf8Of(Ex::encode(c->values[VD::TEXT_STRING].p)) == "hi");

    size_t a = attribute(t, "title", "x");
    c = resolveCustom(t, a);
    expectCustom(c, VD::FACT_ATTRIBUTE, 2);
    TEST_ASSERT(utf8Of(Ex::encode(c->values[VD::FACT_KEY].p)) == "title");
    TEST_ASSERT(utf8Of(Ex::encode(c->values[VD::FACT_VALUE].p)) == "x");

    size_t el = node(t, "div", {a}, {tx});
    c = resolveCustom(t, el);
    expectCustom(c, VD::NODE_ELEMENT, 4);
    TEST_ASSERT(Ex::toPtr(Ex::encode(c->values[VD::EL_NS].p)) == nullptr);   // Nothing
    TEST_ASSERT(utf8Of(Ex::encode(c->values[VD::EL_TAG].p)) == "div");

    size_t ns = nodeNS(t, "http://www.w3.org/2000/svg", "svg", {}, {});
    c = resolveCustom(t, ns);
    expectCustom(c, VD::NODE_ELEMENT, 4);
    Custom* just = static_cast<Custom*>(Ex::toPtr(Ex::encode(c->values[VD::EL_NS].p)));
    TEST_ASSERT(just != nullptr && just->ctor == 0 && just->header.size == 1);
    TEST_ASSERT(utf8Of(Ex::encode(just->values[0].p)) == "http://www.w3.org/2000/svg");

    size_t k = keyed(t, "ul", {}, {{"a", tx}});
    expectCustom(resolveCustom(t, k), VD::NODE_KEYED_ELEMENT, 4);

    size_t f = t.keep(identityClosure());
    size_t m = t.keep(Elm_Kernel_VirtualDom_map(t[f], t[el]));
    expectCustom(resolveCustom(t, m), VD::NODE_MAPPED, 2);

    size_t ans = str(t, "http://www.w3.org/1999/xlink");
    size_t ak = str(t, "xlink:href");
    size_t av = str(t, "#a");
    size_t ansF = t.keep(Elm_Kernel_VirtualDom_attributeNS(t[ans], t[ak], t[av]));
    expectCustom(resolveCustom(t, ansF), VD::FACT_ATTRIBUTE_NS, 3);

    expectCustom(resolveCustom(t, stringProp(t, "id", "x")), VD::FACT_PROPERTY, 2);
    expectCustom(resolveCustom(t, style(t, "color", "red")), VD::FACT_STYLE, 2);

    size_t ev = str(t, "click");
    size_t on = t.keep(Elm_Kernel_VirtualDom_on(t[ev], t[f]));
    c = resolveCustom(t, on);
    expectCustom(c, VD::FACT_EVENT, 3);
    TEST_ASSERT(alloc::isNil(c->values[VD::EV_TAGGERS].p));

    size_t g = t.keep(identityClosure());
    size_t mapped = t.keep(Elm_Kernel_VirtualDom_mapAttribute(t[g], t[on]));
    c = resolveCustom(t, mapped);
    expectCustom(c, VD::FACT_EVENT, 3);
    int taggers = 0;
    for (alloc::ListCursor lc(c->values[VD::EV_TAGGERS].p); !lc.done(); lc.next()) ++taggers;
    TEST_ASSERT(taggers == 1);
    TEST_ASSERT(Elm_Kernel_VirtualDom_mapAttribute(t[g], t[a]).toBits() == t.bits(a));
}

// ---- V2: rooting in the constructors that allocate twice -------------------

/// Checks results of `nodeNS`, `keyedNodeNS` and `mapAttribute`, which each allocate twice, when garbage is allocated
/// around the calls.
///
/// The nursery is the smallest that `scaledHeapConfig` gives. There are 586 rounds. The first allocates no garbage
/// before the three calls, and each later one allocates 7 more Ints before each call than the round before it, so that
/// collections can fall at different places. Nothing checks that one fell inside a call. The HTML of both elements is
/// compared, which shows neither their namespace nor the key of a child. Of the event, only the constructor, the
/// fields' number and boxing, and the name are checked, not its handler or tagger.
void test_rooting_under_gc() {
    Allocator& alloc = initAllocatorScaled(0);
    for (size_t i = 0; i < 4096; i += 7) {
        Tree t;
        size_t ns = str(t, "urn:x");
        size_t tag = str(t, "tag" + std::to_string(i));
        size_t facts = list(t, {attribute(t, "a", "b")});
        size_t kids = list(t, {text(t, "k")});
        size_t kpair = keyed(t, "ul", {}, {{"key", text(t, "kk")}});
        size_t ev = str(t, "click");
        size_t f = t.keep(identityClosure());
        size_t on = t.keep(Elm_Kernel_VirtualDom_on(t[ev], t[f]));
        size_t kkey = str(t, "outer");
        size_t ktup = t.keep(HPtr::fromHPointer(
            alloc::tuple2(alloc::boxed(t.slots[kkey]), alloc::boxed(t.slots[kpair]), 0)));
        size_t ki = list(t, {ktup});

        allocateGarbageInts(alloc, i);
        size_t el = t.keep(Elm_Kernel_VirtualDom_nodeNS(t[ns], t[tag], t[facts], t[kids]));
        allocateGarbageInts(alloc, i);
        size_t kel = t.keep(Elm_Kernel_VirtualDom_keyedNodeNS(t[ns], t[tag], t[facts], t[ki]));
        allocateGarbageInts(alloc, i);
        size_t mapped = t.keep(Elm_Kernel_VirtualDom_mapAttribute(t[f], t[on]));
        allocateGarbageInts(alloc, 3000);

        std::string want = "<tag" + std::to_string(i) + " a=\"b\">k</tag" + std::to_string(i) + ">";
        expectHtml(t, el, want, "nodeNS under GC");
        expectHtml(t, kel,
                   "<tag" + std::to_string(i) + " a=\"b\"><ul>kk</ul></tag" + std::to_string(i) + ">",
                   "keyedNodeNS under GC");
        Custom* c = resolveCustom(t, mapped);
        expectCustom(c, VD::FACT_EVENT, 3);
        TEST_ASSERT(utf8Of(Ex::encode(c->values[VD::EV_NAME].p)) == "click");
    }
}

// ---- V3: lazy --------------------------------------------------------------

/// Adds to `t` a thunk that has captured the first `N` values of `args`, which are indices in `t`, and still needs
/// `()`. Returns its index.
///
/// `args` must have at least `N` entries. Its evaluator is `thunkEvaluator`, so a call gives a text node of the last
/// value captured.
template <int N>
size_t thunkOf(Tree& t, const std::vector<size_t>& args) {
    size_t c = t.keep(eco_alloc_closure_fn(reinterpret_cast<void*>(&thunkEvaluator<N + 1>), N + 1, 0));
    // `cl` stays good through the loop, because `closureCapture` does not collect.
    void* cl = Ex::toPtr(t[c].toBits());
    for (int i = 0; i < N; ++i) TEST_ASSERT(alloc::closureCapture(cl, alloc::boxed(t.slots[args[i]]), PK_Boxed));
    return c;
}

/// Checks that `lazyThunk` returns the node that the thunk makes, for 1 to 8 captured arguments. The writer calls no
/// Elm code, so the thunk must have run already.
///
/// The node shows only the last captured argument, so the places of the others are not checked.
void test_lazy_eager() {
    initAllocator();
    Tree t;
    std::vector<size_t> args;
    for (int i = 1; i <= 8; ++i) args.push_back(str(t, "a" + std::to_string(i)));
    // A node made by `lazyThunk`, by its index in `t`, and the number of arguments its thunk had captured.
    struct Case { int n; size_t node; };
    std::vector<Case> cases;
    cases.push_back({1, t.keep(Elm_Kernel_VirtualDom_lazyThunk(t[thunkOf<1>(t, args)]))});
    cases.push_back({2, t.keep(Elm_Kernel_VirtualDom_lazyThunk(t[thunkOf<2>(t, args)]))});
    cases.push_back({3, t.keep(Elm_Kernel_VirtualDom_lazyThunk(t[thunkOf<3>(t, args)]))});
    cases.push_back({4, t.keep(Elm_Kernel_VirtualDom_lazyThunk(t[thunkOf<4>(t, args)]))});
    cases.push_back({5, t.keep(Elm_Kernel_VirtualDom_lazyThunk(t[thunkOf<5>(t, args)]))});
    cases.push_back({6, t.keep(Elm_Kernel_VirtualDom_lazyThunk(t[thunkOf<6>(t, args)]))});
    cases.push_back({7, t.keep(Elm_Kernel_VirtualDom_lazyThunk(t[thunkOf<7>(t, args)]))});
    cases.push_back({8, t.keep(Elm_Kernel_VirtualDom_lazyThunk(t[thunkOf<8>(t, args)]))});
    for (const Case& c : cases) expectHtml(t, c.node, "a" + std::to_string(c.n), "lazy");
}

// ---- V6: exact HTML --------------------------------------------------------

/// Checks the exact HTML of 26 small pages, each with a number that a failure prints. There is no 25, 27 or 28.
///
/// - 1: escaping in text.
/// - 2 to 6: an empty element, properties written as attributes, two `className` values joined, the later of `class`
///   and `className` winning, and Bool properties.
/// - 7: a void element drops its children.
/// - 8 to 10: styles, alone and with a `style` attribute before or after them.
/// - 11: the text in a `style` element is escaped only at `</`.
/// - 12 to 17: pages built through the filters, with a bad tag, attribute name, URI or property. Case 17 would give the
///   same HTML without the filter on the property's name.
/// - 18 to 20: a tag or attribute name with a space or, for an attribute, a `=` in it is left out. The children of such
///   an element stay.
/// - 21, 22: a custom element with an escaped attribute value, and attribute names put in lower case.
/// - 23: a keyed element inside `Html.map`.
/// - 24: the `value` property of a `textarea` replaces its children.
/// - 26: SVG elements and an attribute with a namespace.
/// - 29: a property whose value is a number.
void test_html_goldens() {
    initAllocator();
    Tree t;
    expectHtml(t, text(t, "a<b>&\"'"), "a&lt;b&gt;&amp;&quot;&#039;", "1");
    expectHtml(t, node(t, "div", {}, {}), "<div></div>", "2");
    expectHtml(t,
               node(t, "div", {stringProp(t, "id", "x"), stringProp(t, "className", "a"),
                               stringProp(t, "className", "b")},
                    {text(t, "hi")}),
               "<div id=\"x\" class=\"a b\">hi</div>", "3");
    expectHtml(t, node(t, "div", {stringProp(t, "className", "a"), attribute(t, "class", "b")}, {}),
               "<div class=\"b\"></div>", "4");
    expectHtml(t, node(t, "div", {attribute(t, "class", "b"), stringProp(t, "className", "a")}, {}),
               "<div class=\"a\"></div>", "5");
    expectHtml(t,
               node(t, "input", {stringProp(t, "type", "checkbox"), boolProp(t, "checked", true),
                                 boolProp(t, "disabled", false)},
                    {}),
               "<input type=\"checkbox\" checked>", "6");
    expectHtml(t, node(t, "br", {}, {text(t, "x")}), "<br>", "7");
    expectHtml(t,
               node(t, "div", {style(t, "color", "red"), style(t, "backgroundColor", "blue"),
                               style(t, "color", "green")},
                    {}),
               "<div style=\"color:green;background-color:blue;\"></div>", "8");
    expectHtml(t, node(t, "div", {attribute(t, "style", "margin: 0"), style(t, "color", "red")}, {}),
               "<div style=\"margin: 0;color:red;\"></div>", "9");
    expectHtml(t, node(t, "div", {style(t, "color", "red"), attribute(t, "style", "margin: 0")}, {}),
               "<div style=\"margin: 0\"></div>", "10");
    expectHtml(t, node(t, "style", {}, {text(t, "a > b {}</style><script>")}, true),
               "<style>a > b {}<\\/style><script></style>", "11");
    expectHtml(t, node(t, "script", {}, {text(t, "x")}, true), "<p>x</p>", "12");
    expectHtml(t, node(t, "div", {attribute(t, "onclick", "alert(1)")}, {}),
               "<div data-onclick=\"alert(1)\"></div>", "13");
    // Builds the fact that `Html.Attributes.href` makes, with the filter it applies.
    auto href = [&](const std::string& url) {
        size_t u = str(t, url);
        u = t.keep(Elm_Kernel_VirtualDom_noJavaScriptUri(t[u]));
        return stringProperty(t, "href", u);
    };
    expectHtml(t, node(t, "a", {href("javascript:alert(1)")}, {text(t, "x")}), "<a href=\"\">x</a>", "14");
    expectHtml(t, node(t, "a", {href("\tjava\tSCRIPT:alert(1)")}, {}), "<a href=\"\"></a>", "15");
    {
        size_t u = str(t, "data:text/html,<b>");
        u = t.keep(Elm_Kernel_VirtualDom_noJavaScriptOrHtmlUri(t[u]));
        expectHtml(t, node(t, "iframe", {stringProperty(t, "src", u)}, {}), "<iframe src=\"\"></iframe>", "16");
    }
    expectHtml(t, node(t, "div", {property(t, "innerHTML", jsonString(t, "<b>"))}, {}), "<div></div>", "17");
    expectHtml(t, node(t, "div onclick=alert(1)", {}, {text(t, "x")}, true), "x", "18");
    expectHtml(t, node(t, "script ", {}, {text(t, "x")}, true), "x", "19");
    expectHtml(t,
               node(t, "div", {attribute(t, "x onclick", "y"), attribute(t, "a=b", "z"),
                               attribute(t, "data-ok", "1")},
                    {}),
               "<div data-ok=\"1\"></div>", "20");
    expectHtml(t, node(t, "my-widget", {attribute(t, "aria-label", "q\"<")}, {}, true),
               "<my-widget aria-label=\"q&quot;&lt;\"></my-widget>", "21");
    expectHtml(t, node(t, "div", {attribute(t, "tabIndex", "1"), attribute(t, "TABINDEX", "2")}, {}),
               "<div tabindex=\"2\"></div>", "22");
    {
        size_t li = node(t, "li", {}, {text(t, "1")});
        size_t ul = keyed(t, "ul", {}, {{"a", li}});
        size_t f = t.keep(identityClosure());
        size_t m = t.keep(Elm_Kernel_VirtualDom_map(t[f], t[ul]));
        expectHtml(t, m, "<ul><li>1</li></ul>", "23");
    }
    expectHtml(t, node(t, "textarea", {stringProp(t, "value", "a<b")}, {text(t, "ignored")}),
               "<textarea>a&lt;b</textarea>", "24");
    {
        size_t xns = str(t, "http://www.w3.org/1999/xlink");
        size_t xk = str(t, "xlink:href");
        size_t xv = str(t, "#a");
        size_t xl = t.keep(Elm_Kernel_VirtualDom_attributeNS(t[xns], t[xk], t[xv]));
        size_t use = nodeNS(t, "http://www.w3.org/2000/svg", "use", {xl}, {});
        size_t svg = nodeNS(t, "http://www.w3.org/2000/svg", "svg", {attribute(t, "viewBox", "0 0 10 10")}, {use});
        expectHtml(t, svg, "<svg viewBox=\"0 0 10 10\"><use xlink:href=\"#a\"></use></svg>", "26");
    }
    expectHtml(t, node(t, "div", {stringProperty(t, "title", t.keep(Elm_Kernel_Json_wrap_Int(3)))}, {}),
               "<div title=\"3\"></div>", "29");
}

// ---- V7: random pages ------------------------------------------------------

/// Writes 10,000 pseudo-random pages and checks the tag names in the HTML. The seed is fixed, so every run of
/// one build makes the same pages.
///
/// A page is an element in an element. Each tag is up to 5 characters of `alphabet`, and may be empty. The inner
/// element has a text of up to 8 characters and up to 3 facts, each an attribute, a style, a string property or a
/// number property.
///
/// The check reads from each `<`, past a `/` that follows it, to the first space or `>`. That text must have no ASCII
/// control character, quote, `<` or `/`. A space or `>` inside a tag name would only end the scan, so neither is
/// detected. Attribute names, attribute values and text are looked at only after a `<` that was left in one of them.
void test_totality_fuzz() {
    initAllocator();
    // The printable characters that the writer rejects in a tag or attribute name, some control characters, some
    // punctuation that it accepts, and two non-ASCII characters. The ASCII letters and digits are added below.
    std::vector<std::string> alphabet = {"\"", "'", "<", ">", "/", "=", " ", "\t", "\n", "\x7f",
                                         "\x01", "&", "-", "_", ":", ";", "\xc3\xa9", "\xe2\x82\xac"};
    for (char c = 'a'; c <= 'z'; ++c) alphabet.push_back(std::string(1, c));
    for (char c = 'A'; c <= 'Z'; ++c) alphabet.push_back(std::string(1, c));
    for (char c = '0'; c <= '9'; ++c) alphabet.push_back(std::string(1, c));
    uint64_t seed = 0x9E3779B97F4A7C15ull;
    // Returns the next number of a xorshift generator.
    auto next = [&]() {
        seed ^= seed << 13;
        seed ^= seed >> 7;
        seed ^= seed << 17;
        return seed;
    };
    // Returns a string of 0 to `maxLen` characters, each picked from `alphabet`.
    auto randStr = [&](size_t maxLen) {
        std::string s;
        size_t n = next() % (maxLen + 1);
        for (size_t i = 0; i < n; ++i) s += alphabet[next() % alphabet.size()];
        return s;
    };
    for (int iter = 0; iter < 10000; ++iter) {
        Tree t;
        std::vector<size_t> facts;
        int nf = static_cast<int>(next() % 4);
        for (int i = 0; i < nf; ++i) {
            switch (next() % 4) {
                case 0: facts.push_back(attribute(t, randStr(6), randStr(6))); break;
                case 1: facts.push_back(style(t, randStr(6), randStr(6))); break;
                case 2: facts.push_back(stringProp(t, next() % 2 ? "title" : randStr(6), randStr(6))); break;
                default: facts.push_back(property(t, randStr(4), t.keep(Elm_Kernel_Json_wrap_Float(
                                                                     static_cast<double>(next() % 1000) / 7.0))));
            }
        }
        size_t inner = node(t, randStr(5), facts, {text(t, randStr(8))});
        size_t outer = node(t, randStr(5), {}, {inner});
        std::string out = html(t, outer);
        for (size_t i = 0; i < out.size(); ++i) {
            if (out[i] != '<') continue;
            size_t j = i + 1;
            if (j < out.size() && out[j] == '/') ++j;
            while (j < out.size() && out[j] != '>' && out[j] != ' ') {
                unsigned char c = static_cast<unsigned char>(out[j]);
                TEST_ASSERT(!(c <= 0x20 || c == 0x7F || c == '"' || c == '\'' || c == '<' || c == '/'));
                ++j;
            }
        }
    }
}

// ---- V5: Strings outside the heap ------------------------------------------
//
// The word of a String may be the plain address of an object outside the heap. The HTML writer, except for the value of
// a property, and the filter kernels, except for `noJavaScriptOrHtmlJson`, read a String through `Export::toPtr`, which
// returns such an address as it is unless its low 43 bits happen to be an address in the heap or in permanent space.
// An interned literal is in permanent space or in the heap. This test covers Strings that are in neither.

/// A UTF-16 String object of up to 16 units that can be placed in static storage.
///
/// It has the layout of the heap's own String object. `staticString` fills it in.
struct StaticString {
    alignas(8) Header header;
    u16 chars[16];
};

/// Makes `s` the String `ascii` and returns its word, which is the address of `s`. `s` must outlive every use of the
/// word.
///
/// `ascii` must be null-terminated ASCII text. Anything after its first 16 characters is dropped.
HPtr staticString(StaticString& s, const char* ascii) {
    std::memset(&s, 0, sizeof(s));
    s.header.tag = Tag_String;
    u32 n = 0;
    for (; ascii[n] != '\0' && n < 16; ++n) s.chars[n] = static_cast<u16>(ascii[n]);
    s.header.size = n;
    return HPtr::fromBits(reinterpret_cast<uint64_t>(&s));
}

/// Checks that three filter kernels read Strings in static storage, and that an element, an attribute and a text node
/// built from such Strings give the expected HTML.
///
/// The values built here hold words that refer to neither the heap nor permanent space. A build that validates the heap
/// can abort if a collection meets one, so the test must stay small enough that none runs before it ends.
void test_raw_literal_arguments() {
    initAllocator();
    static StaticString tagLit, keyLit, valueLit, textLit, scriptLit, onLit, jsLit;
    HPtr tag = staticString(tagLit, "section");
    HPtr key = staticString(keyLit, "title");
    HPtr value = staticString(valueLit, "a<b");
    HPtr txt = staticString(textLit, "hi&");
    TEST_ASSERT(!Allocator::instance().isInHeap(&tagLit));
    TEST_ASSERT(Ex::toPtr(tag.toBits()) == &tagLit);

    TEST_ASSERT(Elm_Kernel_VirtualDom_noScript(tag).toBits() == tag.toBits());
    TEST_ASSERT(utf8Of(Elm_Kernel_VirtualDom_noScript(staticString(scriptLit, "SCRIPT")).toBits()) == "p");
    TEST_ASSERT(utf8Of(Elm_Kernel_VirtualDom_noOnOrFormAction(staticString(onLit, "onload")).toBits()) ==
                "data-onload");
    TEST_ASSERT(utf8Of(Elm_Kernel_VirtualDom_noJavaScriptUri(staticString(jsLit, "javascript")).toBits()) ==
                "javascript");

    Tree t;
    size_t attr = t.keep(Elm_Kernel_VirtualDom_attribute(key, value));
    size_t kid = t.keep(Elm_Kernel_VirtualDom_text(txt));
    size_t facts = list(t, {attr});
    size_t kids = list(t, {kid});
    size_t el = t.keep(Elm_Kernel_VirtualDom_node(tag, t[facts], t[kids]));
    expectHtml(t, el, "<section title=\"a&lt;b\">hi&amp;</section>", "raw literals");
}

// ---- V8: a lone surrogate --------------------------------------------------

/// Checks that a high surrogate with no low one after it is written as three bytes, which are not valid UTF-8.
void test_lone_surrogate() {
    initAllocator();
    Tree t;
    std::u16string s = u"a";
    s.push_back(static_cast<char16_t>(0xD800));
    s.push_back(u'b');
    size_t sx = u16str(t, s);
    size_t tx = t.keep(Elm_Kernel_VirtualDom_text(t[sx]));
    TEST_ASSERT(html(t, tx) == std::string("a\xED\xA0\x80" "b"));
}

}  // namespace

void registerVirtualDomKernelTests(Testing::TestSuite& suite) {
    suite.add(Testing::UnitTest("VirtualDomKernel J1 JsonRead encoder forms", test_jsonread_encoder_forms));
    suite.add(Testing::UnitTest("VirtualDomKernel J2 JsonRead decoded forms", test_jsonread_decoded_forms));
    suite.add(Testing::UnitTest("VirtualDomKernel X1 XSS truth table", test_xss_truth_table));
    suite.add(Testing::UnitTest("VirtualDomKernel V1 layout", test_layout));
    suite.add(Testing::UnitTest("VirtualDomKernel V2 rooting under GC", test_rooting_under_gc));
    suite.add(Testing::UnitTest("VirtualDomKernel V3 lazy eager", test_lazy_eager));
    suite.add(Testing::UnitTest("VirtualDomKernel V4 filter exports", test_filter_exports));
    suite.add(Testing::UnitTest("VirtualDomKernel V5 raw literal arguments", test_raw_literal_arguments));
    suite.add(Testing::UnitTest("VirtualDomKernel V6 html goldens", test_html_goldens));
    suite.add(Testing::UnitTest("VirtualDomKernel V7 totality fuzz", test_totality_fuzz));
    suite.add(Testing::UnitTest("VirtualDomKernel V8 lone surrogate", test_lone_surrogate));
}
