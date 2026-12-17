// elm-explorations/test's HtmlAsJson kernel (plans/eco-0.3.0-elm-explorations-05-test-kernels.md).
//
// Nodes are built through the exported VirtualDom kernels, as compiled Elm code builds them, and every
// intermediate value is kept in one RootedSlots buffer (`Tree`), because any kernel call may collect.
// The Json.Value that toJson and attributeToJson build is written out with Json.encode and compared with
// the text JavaScript's JSON.stringify gives for elm/virtual-dom's dev-mode objects (HtmlAsJson.js hands
// those objects over as they are). Event handlers and taggers are no JSON, so they are covered by the
// E2E programs (test/elm-explorations/src/TestHtml*Test.elm) on every backend.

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
uint64_t minorCount() { return Allocator::instance().getCombinedStats().minor_gc_count; }
#else
uint64_t minorCount() { return 0; }
#endif

// Every value built in a test, rooted in one buffer; handles are indices.
struct Tree {
    alloc::RootedSlots slots{256};
    size_t keep(HPtr h) {
        slots.push(h.toHPointer());
        return slots.size() - 1;
    }
    HPtr operator[](size_t i) { return HPtr::fromHPointer(slots[i]); }
};

size_t str(Tree& t, const std::string& utf8) { return t.keep(HPtr::fromHPointer(alloc::allocStringFromUTF8(utf8))); }

size_t list(Tree& t, const std::vector<size_t>& items) {
    std::vector<HPointer> elems;
    elems.reserve(items.size());
    for (size_t i : items) elems.push_back(t.slots[i]);  // read now; listFromPointers roots them
    return t.keep(HPtr::fromHPointer(alloc::listFromPointers(elems)));
}

size_t text(Tree& t, const std::string& s) {
    size_t sx = str(t, s);
    return t.keep(Elm_Kernel_VirtualDom_text(t[sx]));
}

size_t node(Tree& t, const std::string& tag, const std::vector<size_t>& facts, const std::vector<size_t>& kids) {
    size_t tg = str(t, tag);
    size_t fl = list(t, facts);
    size_t kl = list(t, kids);
    return t.keep(Elm_Kernel_VirtualDom_node(t[tg], t[fl], t[kl]));
}

size_t nodeNS(Tree& t, const std::string& ns, const std::string& tag, const std::vector<size_t>& facts,
              const std::vector<size_t>& kids) {
    size_t n = str(t, ns);
    size_t tg = str(t, tag);
    size_t fl = list(t, facts);
    size_t kl = list(t, kids);
    return t.keep(Elm_Kernel_VirtualDom_nodeNS(t[n], t[tg], t[fl], t[kl]));
}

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

size_t attribute(Tree& t, const std::string& k, const std::string& v) {
    size_t kk = str(t, k);
    size_t vv = str(t, v);
    return t.keep(Elm_Kernel_VirtualDom_attribute(t[kk], t[vv]));
}

size_t attributeNS(Tree& t, const std::string& ns, const std::string& k, const std::string& v) {
    size_t nn = str(t, ns);
    size_t kk = str(t, k);
    size_t vv = str(t, v);
    return t.keep(Elm_Kernel_VirtualDom_attributeNS(t[nn], t[kk], t[vv]));
}

size_t style(Tree& t, const std::string& k, const std::string& v) {
    size_t kk = str(t, k);
    size_t vv = str(t, v);
    return t.keep(Elm_Kernel_VirtualDom_style(t[kk], t[vv]));
}

// Html.Attributes.property k (Json.Encode.string v).
size_t stringProp(Tree& t, const std::string& k, const std::string& v) {
    size_t kk = str(t, k);
    size_t vs = str(t, v);
    size_t vv = t.keep(Elm_Kernel_Json_wrap(t[vs]));
    return t.keep(Elm_Kernel_VirtualDom_property(t[kk], t[vv]));
}

std::string encode(HPtr value) {
    HPtr s = Elm_Kernel_Json_encode(0, value);
    return StringOps::toStdString(Ex::toPtr(s.toBits()));
}

void expectJson(HPtr value, const std::string& want, const char* name) {
    std::string got = encode(value);
    if (got != want) TEST_FAIL(std::string(name) + ": got `" + got + "`, want `" + want + "`");
}

// ---- H1: the node shapes --------------------------------------------------

void test_node_goldens() {
    initAllocatorScaled(0);
    Tree t;
    expectJson(Elm_Kernel_HtmlAsJson_toJson(t[text(t, "hi")]), R"({"$":0,"a":"hi"})", "text");

    // _VirtualDom_organizeFacts: groups in order of their first fact, a later key replaces an earlier
    // one in its place, `class` attributes join with a space, properties at the top level.
    size_t div = node(t, "div",
                      {attribute(t, "class", "a"), style(t, "color", "red"), attribute(t, "id", "x"),
                       stringProp(t, "value", "v"), attribute(t, "class", "b"), style(t, "color", "blue"),
                       stringProp(t, "className", "c"), stringProp(t, "className", "d")},
                      {text(t, "t")});
    expectJson(Elm_Kernel_HtmlAsJson_toJson(t[div]),
               R"({"$":1,"c":"div","d":{"a3":{"class":"a b","id":"x"},"a1":{"color":"blue"},"value":"v",)"
               R"("className":"c d"},"e":[{"$":0,"a":"t"}],"b":1})",
               "element facts");

    // Descendant counts: a text node counts 0, an element its kids plus their counts.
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

// ---- H2: attributeToJson ---------------------------------------------------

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

// ---- H3: a wide tree under collections -------------------------------------
// 10,000 kids in a 64 KB nursery: the conversion collects many times, so every partial result must
// live in the kernel's RootedSlots.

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
    // The conversion itself collected, so the test exercises the kernel's rooting.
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
