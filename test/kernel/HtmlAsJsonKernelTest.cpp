// `Test.Html`, in elm-explorations/test, inspects an `Html msg` by turning it into a `Json.Value` and running JSON
// decoders on that. The decoders look members up by the short names that elm/virtual-dom's objects have in JavaScript.
// If the native kernels built an object with a wrong member name or tag, an Elm test of a view could fail, or
// pass, wrongly. These tests compare what `toJson` and `attributeToJson` build with JSON text written out here.
//
// The nodes and attributes are made by the exported VirtualDom kernels, not laid out by hand. Any of those calls may
// run a collection, which may move the values made so far, so a `Tree` keeps them all in one rooted buffer and the
// tests refer to them by index. The JSON is compared as the text that the kernel of `Json.Encode.encode` writes for it
// with no indentation, so the order of the members is checked too. The expected texts follow the objects that
// elm/virtual-dom builds in JavaScript in a program compiled without `--optimize`, as `JSON.stringify` writes them. No
// JavaScript is run here.
//
// - The node test checks the whole text for a text node; an element with repeated attributes, styles and properties;
//   nested elements with their counts of the nodes below them; a keyed element; and an element in a namespace with an
//   attribute in a namespace.
// - The attribute test checks the whole text for one attribute, one style, one property with a String value, and one
//   attribute in a namespace.
// - The wide tree test converts an element with 10,000 children, in a nursery that starts small and may grow, and
//   checks the whole text. In a build with `ENABLE_GC_STATS` it also checks that at least two minor collections ran
//   during the conversion.
//
// Among what is not tested: event handlers, the functions given to `Html.map` and `Html.Attributes.map`, and nodes made
// with `Html.map`. A handler and a function have no JSON form. The `TestHtmlEvent` programs in
// `test/elm-explorations/src` use them. Also not tested: property values other than Strings, a keyed element in a
// namespace, and a deeply nested tree.

#include "HtmlAsJsonKernelTest.hpp"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/Heap.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/RootedSlots.hpp"
#include "../../runtime/src/allocator/StringOps.hpp"
#include "../../elm-kernel/src/ExportHelpers.hpp"
#include "../../elm-kernel/src/KernelExports.h"
#include "../../elm-explorations-kernel/src/ExplorationsKernelExports.h"
#include "../allocator/TestHelpers.hpp"
#include "../TestSuite.hpp"
#include <string>
#include <vector>

using namespace Elm;
namespace Ex = Elm::Kernel::Export;

namespace {

#if ENABLE_GC_STATS
/// Returns the number of minor collections counted so far in this process, those of heaps since destroyed included.
/// Only a difference between two calls says anything about a test.
uint64_t minorCount() { return Allocator::instance().getCombinedStats().minor_gc_count; }
#else
/// Returns 0, because this build does not count collections.
uint64_t minorCount() { return 0; }
#endif

/// The Elm values that a test has added with `keep`, all of them roots until the `Tree` is destroyed.
///
/// A value is referred to by its index, which stays good when a collection moves the value. A `Tree` must be made after
/// the test has reset the allocator, because it registers its roots with the heap of the calling thread. It cannot be
/// copied.
struct Tree {
    alloc::RootedSlots slots{256};
    /// Adds `h`, which must be current: no collection may have run since it was obtained. Returns its index.
    size_t keep(HPtr h) {
        slots.push(h.toHPointer());
        return slots.size() - 1;
    }
    /// Returns the value with index `i`, which must have come from `keep`. The word may be stale after the next call
    /// that may collect.
    HPtr operator[](size_t i) { return HPtr::fromHPointer(slots[i]); }
};

// Each of the functions below that takes a `Tree` first adds the value it makes to `t`, with the values it needs on the
// way, and returns the index of the result. Each may collect. The `size_t` arguments are indices in `t`.

/// Makes the Elm String with the text `utf8`.
size_t str(Tree& t, const std::string& utf8) { return t.keep(HPtr::fromHPointer(alloc::allocStringFromUTF8(utf8))); }

/// Makes the Elm List of the values `items`, in order.
size_t list(Tree& t, const std::vector<size_t>& items) {
    std::vector<HPointer> elems;
    elems.reserve(items.size());
    for (size_t i : items) elems.push_back(t.slots[i]);  // Current until `listFromPointers`, which roots its own copy.
    return t.keep(HPtr::fromHPointer(alloc::listFromPointers(elems)));
}

/// Makes a text node holding `s`.
size_t text(Tree& t, const std::string& s) {
    size_t sx = str(t, s);
    return t.keep(Elm_Kernel_VirtualDom_text(t[sx]));
}

/// Makes an element named `tag`, in no namespace, with the attributes `facts` and the child nodes `kids`.
size_t node(Tree& t, const std::string& tag, const std::vector<size_t>& facts, const std::vector<size_t>& kids) {
    size_t tg = str(t, tag);
    size_t fl = list(t, facts);
    size_t kl = list(t, kids);
    return t.keep(Elm_Kernel_VirtualDom_node(t[tg], t[fl], t[kl]));
}

/// Makes an element named `tag` in the namespace `ns`, with the attributes `facts` and the child nodes `kids`.
size_t nodeNS(Tree& t, const std::string& ns, const std::string& tag, const std::vector<size_t>& facts,
              const std::vector<size_t>& kids) {
    size_t n = str(t, ns);
    size_t tg = str(t, tag);
    size_t fl = list(t, facts);
    size_t kl = list(t, kids);
    return t.keep(Elm_Kernel_VirtualDom_nodeNS(t[n], t[tg], t[fl], t[kl]));
}

/// Makes a keyed element named `tag`, in no namespace and with no attributes. Each of `kids` is a key and the index of
/// a node.
size_t keyed(Tree& t, const std::string& tag, const std::vector<std::pair<std::string, size_t>>& kids) {
    std::vector<size_t> pairs;
    for (const auto& kv : kids) {
        size_t k = str(t, kv.first);
        HPointer kh = t.slots[k];
        HPointer nh = t.slots[kv.second];
        pairs.push_back(t.keep(HPtr::fromHPointer(alloc::tuple2(alloc::boxed(kh), alloc::boxed(nh), 0))));
    }
    size_t tg = str(t, tag);
    size_t fl = list(t, {});
    size_t kl = list(t, pairs);
    return t.keep(Elm_Kernel_VirtualDom_keyedNode(t[tg], t[fl], t[kl]));
}

/// Makes the attribute `k` with the value `v`.
size_t attribute(Tree& t, const std::string& k, const std::string& v) {
    size_t kk = str(t, k);
    size_t vv = str(t, v);
    return t.keep(Elm_Kernel_VirtualDom_attribute(t[kk], t[vv]));
}

/// Makes the attribute `k` in the namespace `ns` with the value `v`.
size_t attributeNS(Tree& t, const std::string& ns, const std::string& k, const std::string& v) {
    size_t nn = str(t, ns);
    size_t kk = str(t, k);
    size_t vv = str(t, v);
    return t.keep(Elm_Kernel_VirtualDom_attributeNS(t[nn], t[kk], t[vv]));
}

/// Makes the style `k` with the value `v`.
size_t style(Tree& t, const std::string& k, const std::string& v) {
    size_t kk = str(t, k);
    size_t vv = str(t, v);
    return t.keep(Elm_Kernel_VirtualDom_style(t[kk], t[vv]));
}

/// Makes the property `k` whose value is the JSON string `v`. The name and value do not go through the filters that
/// `Html.Attributes.property` applies.
size_t stringProp(Tree& t, const std::string& k, const std::string& v) {
    size_t kk = str(t, k);
    size_t vs = str(t, v);
    size_t vv = t.keep(Elm_Kernel_Json_wrap(t[vs]));
    return t.keep(Elm_Kernel_VirtualDom_property(t[kk], t[vv]));
}

/// Returns the text of the JSON value `value`, in UTF-8, with no white space between tokens. `value` must be current.
/// May collect.
std::string encode(HPtr value) {
    HPtr s = Elm_Kernel_Json_encode(0, value);
    return StringOps::toStdString(Ex::toPtr(s.toBits()));
}

/// Throws, which fails the test, unless `encode` gives exactly `want` for `value`. The message starts with `name`.
/// `value` must be current. May collect.
void expectJson(HPtr value, const std::string& want, const char* name) {
    std::string got = encode(value);
    if (got != want) TEST_FAIL(std::string(name) + ": got `" + got + "`, want `" + want + "`");
}

/// Checks the JSON text that `toJson` gives for five trees, member order included.
void test_node_goldens() {
    initAllocatorScaled(0);
    Tree t;
    expectJson(Elm_Kernel_HtmlAsJson_toJson(t[text(t, "hi")]), R"({"$":0,"a":"hi"})", "text");

    // Attributes ("a3") and styles ("a1") are each gathered in an object of their own, which has the place of its first
    // fact. A property is a member beside those objects. A repeated name keeps its first place and takes the later
    // value, except that the two `class` attributes here, and the two `className` properties, are joined with a space.
    size_t div = node(t, "div",
                      {attribute(t, "class", "a"), style(t, "color", "red"), attribute(t, "id", "x"),
                       stringProp(t, "value", "v"), attribute(t, "class", "b"), style(t, "color", "blue"),
                       stringProp(t, "className", "c"), stringProp(t, "className", "d")},
                      {text(t, "t")});
    expectJson(Elm_Kernel_HtmlAsJson_toJson(t[div]),
               R"({"$":1,"c":"div","d":{"a3":{"class":"a b","id":"x"},"a1":{"color":"blue"},"value":"v",)"
               R"("className":"c d"},"e":[{"$":0,"a":"t"}],"b":1})",
               "element facts");

    // "b" is the number of nodes below an element: its children plus their own counts. A text node has no "b".
    size_t nested = node(t, "div", {}, {node(t, "p", {}, {text(t, "a"), text(t, "b")}), text(t, "c")});
    expectJson(Elm_Kernel_HtmlAsJson_toJson(t[nested]),
               R"({"$":1,"c":"div","d":{},"e":[{"$":1,"c":"p","d":{},"e":[{"$":0,"a":"a"},{"$":0,"a":"b"}],)"
               R"("b":2},{"$":0,"a":"c"}],"b":4})",
               "descendant counts");

    size_t ul = keyed(t, "ul", {{"k1", text(t, "one")}, {"k2", node(t, "li", {}, {})}});
    expectJson(Elm_Kernel_HtmlAsJson_toJson(t[ul]),
               R"({"$":2,"c":"ul","d":{},"e":[{"$":"#2","a":"k1","b":{"$":0,"a":"one"}},)"
               R"({"$":"#2","a":"k2","b":{"$":1,"c":"li","d":{},"e":[],"b":0}}],"b":2})",
               "keyed");

    size_t svg = nodeNS(t, "urn:svg", "circle", {attributeNS(t, "urn:xlink", "href", "#a")}, {});
    expectJson(Elm_Kernel_HtmlAsJson_toJson(t[svg]),
               R"({"$":1,"c":"circle","d":{"a4":{"href":{"f":"urn:xlink","o":"#a"}}},"e":[],"f":"urn:svg","b":0})",
               "namespace");
}

/// Checks the JSON text that `attributeToJson` gives for an attribute, a style, a property and an attribute in a
/// namespace. The value of the property is inside an object of its own, `{"$":0,"a":...}`, unlike in `toJson`.
void test_attribute_goldens() {
    initAllocatorScaled(0);
    Tree t;
    expectJson(Elm_Kernel_HtmlAsJson_attributeToJson(t[attribute(t, "id", "x")]), R"({"$":"a3","n":"id","o":"x"})",
               "attribute");
    expectJson(Elm_Kernel_HtmlAsJson_attributeToJson(t[style(t, "color", "red")]),
               R"({"$":"a1","n":"color","o":"red"})", "style");
    expectJson(Elm_Kernel_HtmlAsJson_attributeToJson(t[stringProp(t, "value", "v")]),
               R"({"$":"a2","n":"value","o":{"$":0,"a":"v"}})", "property");
    expectJson(Elm_Kernel_HtmlAsJson_attributeToJson(t[attributeNS(t, "urn:xlink", "href", "#a")]),
               R"({"$":"a4","n":"href","o":{"f":"urn:xlink","o":"#a"}})", "attributeNS");
}

/// Checks the JSON text of an element with 10,000 children. The nursery starts at the smallest size that
/// `initAllocatorScaled` gives, and may grow while the tree is built and converted.
///
/// The conversion allocates enough to collect while it holds results for many children. A result that the kernel did
/// not keep in a root could then be stale, and the text could be wrong or the test could crash. A collection does not
/// fall at every point where one could, so a missing root can go unnoticed. Only a build with `ENABLE_GC_STATS` checks
/// that collections did run.
void test_wide_tree_under_gc() {
    Allocator& a = initAllocatorScaled(0);
    Tree t;
    constexpr int N = 10000;
    std::vector<size_t> kids;
    kids.reserve(N);
    for (int i = 0; i < N; ++i) {
        size_t cls = attribute(t, "class", "c" + std::to_string(i % 7));
        kids.push_back(node(t, "li", {cls}, {text(t, "k" + std::to_string(i))}));
    }
    size_t root = node(t, "ul", {attribute(t, "id", "root")}, kids);
    allocateGarbageInts(a, 3000);
    const uint64_t m0 = minorCount();
    size_t json = t.keep(Elm_Kernel_HtmlAsJson_toJson(t[root]));
#if ENABLE_GC_STATS
    // With fewer collections the test would say little about the kernel's rooting.
    if (minorCount() < m0 + 2) TEST_FAIL("toJson ran " + std::to_string(minorCount() - m0) + " minor GCs, want >= 2");
#else
    (void)m0;
#endif
    allocateGarbageInts(a, 3000);
    std::string got = encode(t[json]);

    std::string want = R"({"$":1,"c":"ul","d":{"a3":{"id":"root"}},"e":[)";
    for (int i = 0; i < N; ++i) {
        if (i) want += ",";
        want += R"({"$":1,"c":"li","d":{"a3":{"class":"c)" + std::to_string(i % 7) + R"("}},"e":[{"$":0,"a":"k)" +
                std::to_string(i) + R"("}],"b":1})";
    }
    want += R"(],"b":)" + std::to_string(2 * N) + "}";
    if (got != want) {
        size_t at = 0;
        while (at < got.size() && at < want.size() && got[at] == want[at]) ++at;
        TEST_FAIL("wide tree differs at byte " + std::to_string(at) + ": got `" + got.substr(at, 80) + "`, want `" +
                  want.substr(at, 80) + "`");
    }
}

} // namespace

void registerHtmlAsJsonKernelTests(Testing::TestSuite& suite) {
    suite.add(Testing::UnitTest("HtmlAsJsonKernel H1 node goldens", test_node_goldens));
    suite.add(Testing::UnitTest("HtmlAsJsonKernel H2 attribute goldens", test_attribute_goldens));
    suite.add(Testing::UnitTest("HtmlAsJsonKernel H3 wide tree under GC", test_wide_tree_under_gc));
}
