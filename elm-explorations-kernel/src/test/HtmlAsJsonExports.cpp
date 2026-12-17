//===- HtmlAsJsonExports.cpp - elm-explorations/test's HtmlAsJson kernel ---===//
//
// The C exports of `Elm.Kernel.HtmlAsJson`, the kernel behind elm-explorations/test 2.2.1's
// `Test.Html.Internal.Inert` (plans/eco-0.3.0-elm-explorations-05-test-kernels.md, Design 2 and 4).
// `Test.Html` reads an `Html msg` by turning it into a `Json.Value` and decoding that with decoders
// that hard-code the field names of elm/virtual-dom's JavaScript objects
// (`Test/Html/Internal/ElmHtml/InternalTypes.elm`, `Constants.elm`, `Test/Internal/KernelConstants.elm`).
// In JavaScript the kernel hands over the virtual-dom object itself. Native nodes are Customs in the
// layout of `VirtualDomLayout.hpp`, so `toJson` builds a new Json.Value object tree in the JavaScript
// shape instead:
//
//   text      {"$":0, "a":text}
//   element   {"$":1, "c":tag, "d":facts, "e":[kid...], "f":namespace (only under nodeNS), "b":count}
//   keyed     {"$":2, ... as element, each kid {"$":"#2", "a":key, "b":node}}
//   Html.map  {"$":4, "j":tagger, "k":node, "b":1 + node's count}
//
// where `count` is the number of kids plus the sum of the kids' own counts (a text node counts 0), and
// `facts` is what JavaScript's `_VirtualDom_organizeFacts` makes of the fact list, in list order: events
// under "a0" ({name: handler}), styles under "a1", attributes under "a3", namespaced attributes under "a4"
// ({key: {"f": namespace, "o": value}}), and each property at the top level as `key: value`; a later key
// replaces an earlier one in its place, and a `class` attribute or a `className` property joins an earlier
// one with a space. There are no thunk nodes (native `lazy` is eager, VirtualDomExports.cpp) and no custom
// nodes (a markdown node is an ordinary element natively, ruling M8), so neither "$":5 nor "$":3 is
// ever written. JavaScript does not count a lazy node's descendants in its parent's count; here they are
// counted. Nothing in elm-explorations/test reads the count beyond decoding it.
//
// Event handlers and taggers go into the object as the raw Elm values (a `VirtualDom.Handler` Custom, a
// tagger closure): `Json.Decode.value` hands a member that is no JSON back unchanged (JsonValue.hpp,
// `Kind::Other`), so `eventHandler`, which in JavaScript only strips the dev-mode `Json.Decode.value`
// wrapper, is the identity here, and `taggerFunction` (which takes the tagger and its argument, MONO_037)
// applies the tagger as it is. An event's own taggers (`Html.Attributes.map`, kept
// in the fact's tagger list by `mapAttribute`) are composed into its handler as JavaScript's
// `_VirtualDom_mapHandler` does: `Json.map f` of a `Normal` decoder, and of the others a decoder mapping
// the message in the `(msg, Bool)` pair or the `{ message, preventDefault, stopPropagation }` record.
//
// Rooting. Every allocation can move every heap value, so a whole conversion keeps its values in one
// `RootedSlots` (one record on the range stack however deep the tree is) used as a stack: a step reads
// what it needs from its slots, pushes its intermediate results, and leaves exactly its result behind.
// A slot index stays valid across collections; a reference to a slot or a bare address does not.
// Recursion depth is the depth of the `Html` tree.
//
// The behaviour is that of HtmlAsJson.js (BSD-3-Clause, elm-explorations) and of elm/virtual-dom's
// `_VirtualDom_organizeFacts` and `_VirtualDom_mapHandler` (BSD-3-Clause); the code is new.
//
//===----------------------------------------------------------------------===//

#include "ExplorationsKernelExports.h"
#include "ExportHelpers.hpp"
#include "KernelExports.h"
#include "virtual-dom/VirtualDomLayout.hpp"
#include "allocator/Allocator.hpp"
#include "allocator/Heap.hpp"
#include "allocator/HeapHelpers.hpp"
#include "allocator/JsonMapping.hpp"
#include "allocator/JsonValue.hpp"
#include "allocator/RootedSlots.hpp"
#include "allocator/RuntimeExports.h"
#include "allocator/StringOps.hpp"
#include "platform/ClosureCall.hpp"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace Elm;
using namespace Elm::Kernel;
using namespace Elm::Kernel::VirtualDom;
using Elm::alloc::RootedSlots;
using Elm::Platform::KSlot;

namespace {

/// Returns the heap handle that the kernel word `h` carries.
HPointer dec(HPtr h) { return Export::decode(h.toBits()); }
/// Returns the kernel word for the heap handle `h`.
HPtr enc(HPointer h) { return HPtr::fromBits(Export::encode(h)); }
/// Returns the word of `h`.
uint64_t bitsOf(HPointer h) { return Export::encode(h); }

/// Returns the object `h` refers to, which must be a heap object (not a constant). A bare address,
/// stale after the next allocation.
void* obj(HPointer h) { return Export::toPtr(bitsOf(h)); }

/// Returns a copy, in C++ memory, of the units of the String `h` (R3 of VirtualDomExports.cpp: a String
/// may be the raw address of an interned literal, which `Export::toPtr` resolves).
std::u16string units(HPointer h) { return StringOps::toStdU16String(Export::toPtr(bitsOf(h))); }

/// Returns whether the word `h` is a String (the Empty constant counts as "").
bool isString(HPointer h) { return json::classify(bitsOf(h)) == json::Kind::String; }

[[noreturn]] void corrupt(const char* what, unsigned v) {
    std::fprintf(stderr, "[eco] FATAL: Elm.Kernel.HtmlAsJson: %s %u is not a virtual-dom value\n", what, v);
    std::abort();
}

/// Pushes a new String of the ASCII text `s`. A GC point.
void pushStr(RootedSlots& s, const char* text) { s.push(alloc::allocStringFromUTF8(text)); }

/// Pushes the Int Value `v`. A GC point.
void pushInt(RootedSlots& s, i64 v) { s.push(json::makeInt(v)); }

/// Returns the object Value of the `m` members whose keys and values alternate in `s` from `from`
/// (key 0, value 0, key 1, ...), in that order, built as `Json.Encode.object` builds one, so the members
/// are in JavaScript's order. Leaves `s` as it found it. A GC point.
HPointer objectOf(RootedSlots& s, size_t from, size_t m) {
    const size_t at = s.size();
    s.push(dec(Elm_Kernel_Json_emptyObject()));
    for (size_t i = 0; i < m; ++i) {
        // The three words are read from their slots just before the call; addField's one allocation
        // roots them (R1).
        HPointer cell = dec(Elm_Kernel_Json_addField(enc(s[from + 2 * i]), enc(s[from + 2 * i + 1]), enc(s[at])));
        s[at] = cell;
    }
    HPointer r = dec(Elm_Kernel_Json_wrap(enc(s[at])));
    s.truncate(at);
    return r;
}

/// Replaces the slots from `from` on with the one slot `r`. Does not allocate.
void collapse(RootedSlots& s, size_t from, HPointer r) {
    s.truncate(from);
    s.push(r);
}

/// Pushes every element of the list in slot `listAt` (each a boxed value). Returns how many. Does not
/// allocate.
size_t pushList(RootedSlots& s, size_t listAt) {
    size_t n = 0;
    alloc::ListCursor c(s[listAt]);
    while (!c.done()) {
        s.push(c.current().p);
        ++n;
        c.next();
    }
    return n;
}

//===----------------------------------------------------------------------===//
// Event handlers: _VirtualDom_mapHandler
//===----------------------------------------------------------------------===//

/// The constructors of elm/virtual-dom's `Handler msg`, in declaration order.
constexpr u16 HANDLER_NORMAL = 0;
constexpr u16 HANDLER_CUSTOM = 3;

/// Evaluates `\pair -> (f (first pair), second pair)` with `f` captured in `args[0]` and the pair, a
/// `(msg, Bool)`, in `args[1]`: the mapper of a `MayStopPropagation` or `MayPreventDefault` decoder
/// (JavaScript's `_VirtualDom_mapEventTuple`). The message is passed to `f` in its own kind and the result
/// is stored in the kind `f` returns, so no primitive is boxed.
void* mapEventTupleEval(void* args[]) {
    HPointer f = Export::decode(reinterpret_cast<uint64_t>(args[0]));
    HPointer pair = Export::decode(reinterpret_cast<uint64_t>(args[1]));
    Elm::StackRootGuard g(&f, &pair);
    const Tuple2* t = static_cast<const Tuple2*>(obj(pair));
    KSlot msg{0, static_cast<uint8_t>(Elm::tupleFieldKind(t->header.unboxed, 0))};
    std::memcpy(&msg.bits, &t->a, sizeof msg.bits);
    msg = Platform::toKind(msg, Platform::nextParamKind(f));
    KSlot r = Platform::callClosureK(f, &msg, 1);
    Platform::KSlotRoot rr(r);
    t = static_cast<const Tuple2*>(obj(pair));  // `pair` is current again after the call
    const u32 bKind = Elm::tupleFieldKind(t->header.unboxed, 1);
    HPointer out = alloc::tuple2(Platform::unboxableOf(r), t->b, static_cast<u32>(r.kind) | (bKind << 2));
    return reinterpret_cast<void*>(Export::encode(out));
}

/// Evaluates `\h -> { h | message = f h.message }` with `f` captured in `args[0]` and the record
/// `{ message, preventDefault, stopPropagation }` in `args[1]`: the mapper of a `Custom` decoder
/// (JavaScript's `_VirtualDom_mapEventRecord`). The fields are in layout order, by name, so `message` is
/// slot 0 whatever its kind; it is passed and stored in its own kinds, as in `mapEventTupleEval`.
void* mapEventRecordEval(void* args[]) {
    HPointer f = Export::decode(reinterpret_cast<uint64_t>(args[0]));
    HPointer rec = Export::decode(reinterpret_cast<uint64_t>(args[1]));
    Elm::StackRootGuard g(&f, &rec);
    const Record* r0 = static_cast<const Record*>(obj(rec));
    if (r0->header.size != 3) corrupt("event record of size", r0->header.size);
    KSlot msg{0, static_cast<uint8_t>(Elm::recordSlotKind(r0, 0))};
    std::memcpy(&msg.bits, &r0->values[0], sizeof msg.bits);
    msg = Platform::toKind(msg, Platform::nextParamKind(f));
    KSlot m = Platform::callClosureK(f, &msg, 1);
    Platform::KSlotRoot mr(m);
    const Record* r1 = static_cast<const Record*>(obj(rec));
    std::vector<Unboxable> values{Platform::unboxableOf(m), r1->values[1], r1->values[2]};
    std::vector<u8> kinds{m.kind, static_cast<u8>(Elm::recordSlotKind(r1, 1)),
                          static_cast<u8>(Elm::recordSlotKind(r1, 2))};
    HPointer out = alloc::record(values, kinds);
    return reinterpret_cast<void*>(Export::encode(out));
}

/// Returns the handler in slot `hAt` mapped by the tagger in slot `fAt`, as `_VirtualDom_mapHandler`
/// does: the same constructor around `Json.map f decoder` for `Normal`, and around the decoder mapped by
/// a closure over `f` (`mapEventTupleEval`, `mapEventRecordEval`) for the others. Leaves `s` as it found
/// it. A GC point.
HPointer mapHandler(RootedSlots& s, size_t fAt, size_t hAt) {
    const size_t base = s.size();
    const void* hp = obj(s[hAt]);
    if (!hp || alloc::getTag(const_cast<void*>(hp)) != Tag_Custom) corrupt("handler of tag", hp ? alloc::getTag(const_cast<void*>(hp)) : 0);
    const Custom* hc = static_cast<const Custom*>(hp);
    const u16 ctor = static_cast<u16>(hc->ctor);
    if (ctor > HANDLER_CUSTOM || hc->header.size != 1) corrupt("handler constructor", ctor);
    s.push(hc->values[0].p);  // the decoder
    const size_t decAt = base;
    if (ctor == HANDLER_NORMAL) {
        s.push(s[fAt]);
    } else {
        HPointer cl = alloc::allocClosure(ctor == HANDLER_CUSTOM ? mapEventRecordEval : mapEventTupleEval, 2);
        // Nothing allocates between here and the capture.
        alloc::closureCapture(Allocator::resolveFast(cl), alloc::boxed(s[fAt]), true);
        s.push(cl);
    }
    HPointer mapped = dec(Elm_Kernel_Json_map1(enc(s[base + 1]), enc(s[decAt])));
    s.truncate(base);
    std::vector<Unboxable> v(1);
    v[0].p = mapped;
    return alloc::custom(ctor, v, u64{0});
}

/// Returns the handler in slot `hAt` with the taggers of the list in slot `taggersAt` composed into it,
/// outermost first in the list, so the last is applied first (`mapAttribute` conses each new, outer,
/// tagger on). Leaves `s` as it found it. A GC point.
HPointer composeHandler(RootedSlots& s, size_t hAt, size_t taggersAt) {
    const size_t base = s.size();
    const size_t n = pushList(s, taggersAt);
    s.push(s[hAt]);
    const size_t cur = base + n;
    for (size_t i = n; i > 0; --i) {
        HPointer h = mapHandler(s, base + i - 1, cur);
        s[cur] = h;
    }
    HPointer r = s[cur];
    s.truncate(base);
    return r;
}

//===----------------------------------------------------------------------===//
// Facts: _VirtualDom_organizeFacts
//===----------------------------------------------------------------------===//

/// One member of an object being organised: its key's units, and the slots of its key and value.
struct Member {
    std::u16string key;
    size_t keyAt;
    size_t valueAt;
};

/// The groups of facts under a fixed key: events, styles, attributes, namespaced attributes.
enum Group { G_EVENTS = 0, G_STYLES = 1, G_ATTRS = 2, G_NS_ATTRS = 3, G_COUNT = 4 };
constexpr const char* kGroupKey[G_COUNT] = {"a0", "a1", "a3", "a4"};

/// A top-level member: a property, or the place of a group, made when its first fact is met.
struct Top {
    bool isGroup;
    Group group;
    Member member;  // a property's
};

/// Returns the index of the member keyed `key` in `ms`, or -1.
long find(const std::vector<Member>& ms, const std::u16string& key) {
    for (size_t i = 0; i < ms.size(); ++i)
        if (ms[i].key == key) return static_cast<long>(i);
    return -1;
}

/// Sets `key` to the value in slot `valueAt` in `ms`: replaces the value of an existing member in its
/// place, or appends one. `joinClass` joins a String value to an earlier non-empty String with a space,
/// as `_VirtualDom_addClass` does (`classes ? classes + ' ' + newClass : newClass`); then the joined
/// String is pushed and used. A GC point when it joins.
void setMember(RootedSlots& s, std::vector<Member>& ms, std::u16string key, size_t keyAt, size_t valueAt,
               bool joinClass) {
    long at = find(ms, key);
    if (at < 0) {
        ms.push_back(Member{std::move(key), keyAt, valueAt});
        return;
    }
    Member& m = ms[static_cast<size_t>(at)];
    if (joinClass && isString(s[m.valueAt]) && isString(s[valueAt])) {
        std::u16string old = units(s[m.valueAt]);
        if (!old.empty()) {
            std::u16string joined = old + u" " + units(s[valueAt]);
            s.push(alloc::allocString(joined));
            valueAt = s.size() - 1;
        }
    }
    m.valueAt = valueAt;
}

/// Pushes the facts object of the fact list in slot `listAt`. A GC point.
void pushFacts(RootedSlots& s, size_t listAt) {
    const size_t base = s.size();
    const size_t n = pushList(s, listAt);
    std::vector<Top> top;
    std::vector<Member> groups[G_COUNT];
    auto useGroup = [&](Group g) {
        for (const Top& t : top)
            if (t.isGroup && t.group == g) return;
        top.push_back(Top{true, g, Member{}});
    };
    for (size_t i = 0; i < n; ++i) {
        const size_t factAt = base + i;
        const Custom* f = static_cast<const Custom*>(obj(s[factAt]));
        if (!f || alloc::getTag(const_cast<Custom*>(f)) != Tag_Custom) corrupt("fact of tag", f ? alloc::getTag(const_cast<Custom*>(f)) : 0);
        switch (f->ctor) {
        case FACT_PROPERTY: {
            s.push(f->values[FACT_KEY].p);
            s.push(f->values[FACT_VALUE].p);
            const size_t keyAt = s.size() - 2;
            std::u16string key = units(s[keyAt]);
            const bool cls = key == u"className";
            long at = -1;
            for (size_t j = 0; j < top.size(); ++j)
                if (!top[j].isGroup && top[j].member.key == key) at = static_cast<long>(j);
            if (at < 0) {
                top.push_back(Top{false, G_EVENTS, Member{std::move(key), keyAt, keyAt + 1}});
            } else {
                std::vector<Member> one{top[static_cast<size_t>(at)].member};
                setMember(s, one, key, keyAt, keyAt + 1, cls);
                top[static_cast<size_t>(at)].member = one[0];
            }
            break;
        }
        case FACT_ATTRIBUTE:
        case FACT_STYLE: {
            const Group g = f->ctor == FACT_STYLE ? G_STYLES : G_ATTRS;
            s.push(f->values[FACT_KEY].p);
            s.push(f->values[FACT_VALUE].p);
            const size_t keyAt = s.size() - 2;
            std::u16string key = units(s[keyAt]);
            const bool cls = g == G_ATTRS && key == u"class";
            useGroup(g);
            setMember(s, groups[g], std::move(key), keyAt, keyAt + 1, cls);
            break;
        }
        case FACT_ATTRIBUTE_NS: {
            // {"f": namespace, "o": value}
            s.push(f->values[NS_KEY].p);
            const size_t keyAt = s.size() - 1;
            const size_t pairs = s.size();
            pushStr(s, "f");
            s.push(static_cast<const Custom*>(obj(s[factAt]))->values[NS_NAMESPACE].p);
            pushStr(s, "o");
            s.push(static_cast<const Custom*>(obj(s[factAt]))->values[NS_VALUE].p);
            HPointer v = objectOf(s, pairs, 2);
            collapse(s, pairs, v);
            useGroup(G_NS_ATTRS);
            setMember(s, groups[G_NS_ATTRS], units(s[keyAt]), keyAt, keyAt + 1, false);
            break;
        }
        case FACT_EVENT: {
            s.push(f->values[EV_NAME].p);
            s.push(f->values[EV_HANDLER].p);
            s.push(f->values[EV_TAGGERS].p);
            const size_t nameAt = s.size() - 3;
            HPointer h = composeHandler(s, nameAt + 1, nameAt + 2);
            s[nameAt + 1] = h;
            useGroup(G_EVENTS);
            setMember(s, groups[G_EVENTS], units(s[nameAt]), nameAt, nameAt + 1, false);
            break;
        }
        default:
            corrupt("fact constructor", static_cast<unsigned>(f->ctor));
        }
    }
    // The object: each top-level member in its place, a group as the object of its members.
    const size_t pairs = s.size();
    for (const Top& t : top) {
        if (!t.isGroup) {
            s.push(s[t.member.keyAt]);
            s.push(s[t.member.valueAt]);
            continue;
        }
        pushStr(s, kGroupKey[t.group]);
        const size_t from = s.size();
        for (const Member& m : groups[t.group]) {
            s.push(s[m.keyAt]);
            s.push(s[m.valueAt]);
        }
        HPointer g = objectOf(s, from, groups[t.group].size());
        collapse(s, from, g);
    }
    HPointer facts = objectOf(s, pairs, top.size());
    collapse(s, base, facts);
}

//===----------------------------------------------------------------------===//
// Nodes
//===----------------------------------------------------------------------===//

/// Pushes the Json.Value of the node in slot `at` and returns its descendants count as JavaScript's
/// parent reads it (`kid.b || 0`): 0 for a text node. A GC point.
i64 pushNode(RootedSlots& s, size_t at) {
    const size_t base = s.size();
    const Custom* n = static_cast<const Custom*>(obj(s[at]));
    if (!n || alloc::getTag(const_cast<Custom*>(n)) != Tag_Custom) corrupt("node of tag", n ? alloc::getTag(const_cast<Custom*>(n)) : 0);
    switch (n->ctor) {
    case NODE_TEXT: {
        s.push(n->values[TEXT_STRING].p);
        const size_t textAt = base;
        const size_t pairs = s.size();
        pushStr(s, "$");
        pushInt(s, 0);
        pushStr(s, "a");
        s.push(s[textAt]);
        HPointer r = objectOf(s, pairs, 2);
        collapse(s, base, r);
        return 0;
    }
    case NODE_MAPPED: {
        s.push(n->values[MAPPED_TAGGER].p);
        s.push(n->values[MAPPED_NODE].p);
        const size_t taggerAt = base, nodeAt = base + 1;
        const i64 count = 1 + pushNode(s, nodeAt);
        const size_t jsonAt = base + 2;
        const size_t pairs = s.size();
        pushStr(s, "$");
        pushInt(s, 4);
        pushStr(s, "j");
        s.push(s[taggerAt]);
        pushStr(s, "k");
        s.push(s[jsonAt]);
        pushStr(s, "b");
        pushInt(s, count);
        HPointer r = objectOf(s, pairs, 4);
        collapse(s, base, r);
        return count;
    }
    case NODE_ELEMENT:
    case NODE_KEYED_ELEMENT: {
        const bool keyed = n->ctor == NODE_KEYED_ELEMENT;
        s.push(n->values[EL_NS].p);
        s.push(n->values[EL_TAG].p);
        s.push(n->values[EL_FACTS].p);
        s.push(n->values[EL_KIDS].p);
        const size_t nsAt = base, tagAt = base + 1, factsAt = base + 2, kidsAt = base + 3;
        const size_t kidsFrom = s.size();
        const size_t nKids = pushList(s, kidsAt);
        // One result slot per kid, filled in order.
        const size_t resFrom = s.size();
        for (size_t i = 0; i < nKids; ++i) s.push(alloc::listNil());
        i64 count = static_cast<i64>(nKids);
        for (size_t i = 0; i < nKids; ++i) {
            const size_t mark = s.size();
            if (!keyed) {
                count += pushNode(s, kidsFrom + i);
                HPointer kid = s[mark];
                s[resFrom + i] = kid;
            } else {
                // A `(key, node)` pair: {"$":"#2", "a":key, "b":node}.
                const Tuple2* t = static_cast<const Tuple2*>(obj(s[kidsFrom + i]));
                s.push(t->a.p);
                s.push(t->b.p);
                count += pushNode(s, mark + 1);
                const size_t pairs = s.size();
                pushStr(s, "$");
                pushStr(s, "#2");
                pushStr(s, "a");
                s.push(s[mark]);
                pushStr(s, "b");
                s.push(s[mark + 2]);
                HPointer pair = objectOf(s, pairs, 3);
                s[resFrom + i] = pair;
            }
            s.truncate(mark);
        }
        HPointer kids = json::buildArrayForm(s, resFrom, nKids);
        collapse(s, kidsFrom, kids);
        const size_t kidsJsonAt = kidsFrom;
        pushFacts(s, factsAt);
        const size_t factsJsonAt = kidsJsonAt + 1;
        const size_t pairs = s.size();
        pushStr(s, "$");
        pushInt(s, keyed ? 2 : 1);
        pushStr(s, "c");
        s.push(s[tagAt]);
        pushStr(s, "d");
        s.push(s[factsJsonAt]);
        pushStr(s, "e");
        s.push(s[kidsJsonAt]);
        size_t m = 4;
        // `Just ns`: the namespace under "f" (JavaScript's field is undefined otherwise).
        if (obj(s[nsAt]) != nullptr) {
            pushStr(s, "f");
            // Read after the allocation above.
            s.push(static_cast<const Custom*>(obj(s[nsAt]))->values[0].p);
            ++m;
        }
        pushStr(s, "b");
        pushInt(s, count);
        ++m;
        HPointer r = objectOf(s, pairs, m);
        collapse(s, base, r);
        return count;
    }
    default:
        corrupt("node constructor", static_cast<unsigned>(n->ctor));
    }
}

/// Pushes the attribute Value of the fact in slot `at` (Design 2): {"$":tag, "n":key, "o":value}, with
/// "a3" attributes, "a1" styles, "a4" namespaced attributes whose "o" is {"f": namespace, "o": value},
/// "a2" properties whose "o" is the dev-mode wrapper {"$":0, "a": value} the decoder reads with
/// `at ["o","a"]`, and "a0" events whose "o" is the handler (the decoder rejects those, as in
/// JavaScript). A GC point.
void pushAttribute(RootedSlots& s, size_t at) {
    const size_t base = s.size();
    const Custom* f = static_cast<const Custom*>(obj(s[at]));
    if (!f || alloc::getTag(const_cast<Custom*>(f)) != Tag_Custom) corrupt("fact of tag", f ? alloc::getTag(const_cast<Custom*>(f)) : 0);
    const u16 ctor = static_cast<u16>(f->ctor);
    const char* tag = nullptr;
    switch (ctor) {
    case FACT_ATTRIBUTE: tag = "a3"; break;
    case FACT_STYLE: tag = "a1"; break;
    case FACT_PROPERTY: tag = "a2"; break;
    case FACT_ATTRIBUTE_NS: tag = "a4"; break;
    case FACT_EVENT: tag = "a0"; break;
    default: corrupt("fact constructor", ctor);
    }
    // The key and the value, in slots base and base + 1.
    if (ctor == FACT_ATTRIBUTE_NS) {
        s.push(f->values[NS_KEY].p);
        const size_t pairs = s.size();
        pushStr(s, "f");
        s.push(static_cast<const Custom*>(obj(s[at]))->values[NS_NAMESPACE].p);
        pushStr(s, "o");
        s.push(static_cast<const Custom*>(obj(s[at]))->values[NS_VALUE].p);
        HPointer v = objectOf(s, pairs, 2);
        collapse(s, pairs, v);
    } else if (ctor == FACT_EVENT) {
        s.push(f->values[EV_NAME].p);
        s.push(f->values[EV_HANDLER].p);
        s.push(f->values[EV_TAGGERS].p);
        HPointer h = composeHandler(s, base + 1, base + 2);
        s[base + 1] = h;
        s.truncate(base + 2);
    } else if (ctor == FACT_PROPERTY) {
        s.push(f->values[FACT_KEY].p);
        s.push(f->values[FACT_VALUE].p);
        const size_t pairs = s.size();
        pushStr(s, "$");
        pushInt(s, 0);
        pushStr(s, "a");
        s.push(s[base + 1]);
        HPointer v = objectOf(s, pairs, 2);
        s.truncate(pairs);
        s[base + 1] = v;
    } else {
        s.push(f->values[FACT_KEY].p);
        s.push(f->values[FACT_VALUE].p);
    }
    const size_t pairs = s.size();
    pushStr(s, "$");
    pushStr(s, tag);
    pushStr(s, "n");
    s.push(s[base]);
    pushStr(s, "o");
    s.push(s[base + 1]);
    HPointer r = objectOf(s, pairs, 3);
    collapse(s, base, r);
}

} // namespace

extern "C" {

HPtr Elm_Kernel_HtmlAsJson_toJson(HPtr html) {
    RootedSlots s(64);
    s.push(dec(html));
    pushNode(s, 0);
    return enc(s[1]);
}

HPtr Elm_Kernel_HtmlAsJson_attributeToJson(HPtr attribute) {
    RootedSlots s(16);
    s.push(dec(attribute));
    pushAttribute(s, 0);
    return enc(s[1]);
}

// The handler and the tagger are stored in the object as themselves, and `Json.Decode.value` hands them
// back unchanged, so there is no wrapper to strip.
HPtr Elm_Kernel_HtmlAsJson_eventHandler(HPtr event) { return event; }

// `taggerFunction tagger = Elm.Kernel.HtmlAsJson.taggerFunction tagger` is no alias, so the kernel takes
// the two arguments of its reference's type `Tagger -> (a -> msg)` (MONO_037): it applies the tagger to
// the value. Both arrive boxed and the result leaves boxed, as for every polymorphic kernel (REP_ABI_001).
HPtr Elm_Kernel_HtmlAsJson_taggerFunction(HPtr tagger, HPtr value) {
    uint64_t arg = value.toBits();
    return eco_apply_closure(tagger, &arg, 1);
}

} // extern "C"
