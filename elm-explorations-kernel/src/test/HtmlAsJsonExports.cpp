//===- HtmlAsJsonExports.cpp - elm-explorations/test's HtmlAsJson kernel ---===//
//
// `Test.Html`, in elm-explorations/test, inspects an `Html msg` by turning it into a `Json.Value` and running JSON
// decoders on that. The decoders expect the objects that elm/virtual-dom builds in JavaScript, and know the names of
// their members. A native node is not such an object: it is a `Custom` in the layout of `VirtualDomLayout.hpp`. The
// kernels `toJson` and `attributeToJson` build a JSON object for those decoders from a native node or attribute.
//
// `ExplorationsKernelExports.h` states the shape of the objects and the contract of each kernel. Most of this file
// builds them, in three layers: event handlers, then the *facts* of an element (its attributes, properties, styles
// and event handlers), then nodes.
//
// Two kinds of node that JavaScript has do not occur here. There is no node of type 3, a custom one: a Markdown node,
// for example, is an ordinary element. There is no node of type 5, a deferred one, because `Html.Lazy` calls its
// function at once in a native program. If a lazy function returned one of the nodes below an element, the element's
// count of the nodes below it therefore includes those below that one, which JavaScript leaves out. `Test.Html` decodes
// the count and does not use it.
//
// An event handler and a *tagger*, which is a function given to `Html.map` or `Html.Attributes.map`, have no JSON
// form. The functions that `Html.Attributes.map` applied to an event handler are composed into it. The handler, and the
// function of an `Html.map`, are put into the object as Elm values. That works because `Json.Decode.value` returns such
// a member unchanged. In JavaScript it can return a value in a wrapper, which the JavaScript versions of `eventHandler`
// and `taggerFunction` remove. Here there is none to remove.
//
// Rooting. A *GC point* is a call that may run a collection, which may move or free an object. A collection corrects a
// reference held in a root, such as a slot of a `RootedSlots`, but not one in a C++ variable that is not a root. A
// conversion therefore keeps its Elm values in one `RootedSlots`, however deep the tree, and uses it as a stack.
// `mapHandler`, `composeHandler`, `pushFacts`, `pushNode` and `pushAttribute` are given the slot indices of their
// values, which a collection does not change. Neither the address of an object nor a word copied out of a slot may be
// used after a GC point, and a reference to a slot does not survive a push. A function named `push...` leaves its
// results on top of the slots that were there before.
//
// The depth of the C++ recursion follows that of the `Html` tree.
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
/// Returns the bits of the word for `h`.
uint64_t bitsOf(HPointer h) { return Export::encode(h); }

/// Returns the address of the object that `h` refers to, or null if `h` is an embedded constant such as `Nothing`. The
/// address is stale after the next GC point.
void* obj(HPointer h) { return Export::toPtr(bitsOf(h)); }

/// Returns a copy, in C++ memory, of the UTF-16 units of the String `h`, which may be a literal outside the collected
/// heap.
std::u16string units(HPointer h) { return StringOps::toStdU16String(Export::toPtr(bitsOf(h))); }

/// Returns whether the `Json.Value` `h` is a String. The Empty constant is one, the empty String.
bool isString(HPointer h) { return json::classify(bitsOf(h)) == json::Kind::String; }

/// Prints that `what`, followed by the number `v`, is not a virtual-dom value, and aborts the process.
[[noreturn]] void corrupt(const char* what, unsigned v) {
    std::fprintf(stderr, "[eco] FATAL: Elm.Kernel.HtmlAsJson: %s %u is not a virtual-dom value\n", what, v);
    std::abort();
}

/// Pushes a String holding `text`, which must be UTF-8. A GC point.
void pushStr(RootedSlots& s, const char* text) { s.push(alloc::allocStringFromUTF8(text)); }

/// Pushes the JSON number `v`. A GC point.
void pushInt(RootedSlots& s, i64 v) { s.push(json::makeInt(v)); }

/// Returns the JSON object of the `m` members in `s` from slot `from` on, each a key, which must be a String, followed
/// by its value. A GC point. `s` has the same slots afterwards.
///
/// The object is built by the kernels behind `Json.Encode.object`, so the order of the members, and what becomes of a
/// repeated key, are as `Json.wrap` gives them.
HPointer objectOf(RootedSlots& s, size_t from, size_t m) {
    const size_t at = s.size();
    s.push(dec(Elm_Kernel_Json_emptyObject()));
    for (size_t i = 0; i < m; ++i) {
        // Read from their slots each time, because the call before may have collected. `addField` roots them.
        HPointer cell = dec(Elm_Kernel_Json_addField(enc(s[from + 2 * i]), enc(s[from + 2 * i + 1]), enc(s[at])));
        s[at] = cell;
    }
    HPointer r = dec(Elm_Kernel_Json_wrap(enc(s[at])));
    s.truncate(at);
    return r;
}

/// Replaces the slots from `from` on with one slot holding `r`, which must be current. Not a GC point.
void collapse(RootedSlots& s, size_t from, HPointer r) {
    s.truncate(from);
    s.push(r);
}

/// Pushes the elements of the list in slot `listAt`, in order, and returns how many there are. Each must be a heap
/// word, not a raw Int, Float or Char. Not a GC point.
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

// Constructor indices of elm/virtual-dom's `Handler msg`. Those between these two are `MayStopPropagation`, 1, and
// `MayPreventDefault`, 2.

/// The index of `Normal`, the first constructor, whose decoder gives the message itself.
constexpr u16 HANDLER_NORMAL = 0;
/// The index of `Custom`, the last constructor, whose decoder gives a record with the message in it.
constexpr u16 HANDLER_CUSTOM = 3;

/// Evaluates `\pair -> ( f (first pair), second pair )`, where `args[0]` is the word of `f` and `args[1]` that of
/// `pair`, a `( msg, Bool )`, and returns the word of the new pair. A GC point.
///
/// It is the evaluator of the closure that `mapHandler` maps over the decoder of a `MayStopPropagation` or
/// `MayPreventDefault` handler, as `_VirtualDom_mapEventTuple` is in JavaScript. An Int, Float or Char message stays
/// raw if `f` takes it raw, and the result is stored in the kind in which `callClosureK` returns it.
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
    t = static_cast<const Tuple2*>(obj(pair));  // read again: the call may have moved the pair
    const u32 bKind = Elm::tupleFieldKind(t->header.unboxed, 1);
    HPointer out = alloc::tuple2(Platform::unboxableOf(r), t->b, static_cast<u32>(r.kind) | (bKind << 2));
    return reinterpret_cast<void*>(Export::encode(out));
}

/// Evaluates `\h -> { h | message = f h.message }`, where `args[0]` is the word of `f` and `args[1]` that of `h`, a
/// `{ message, stopPropagation, preventDefault }`, and returns the word of the new record. A GC point. Aborts if the
/// record does not have three fields.
///
/// It is the evaluator of the closure that `mapHandler` maps over the decoder of a `Custom` handler, as
/// `_VirtualDom_mapEventRecord` is in JavaScript. A record's raw fields come first and then its boxed ones, each group
/// ordered by name. The two Bools are always boxed, so `message` is in slot 0 whether it is raw or boxed, both before
/// and after `f`. Kinds are treated as in `mapEventTupleEval`.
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

/// Returns a new handler that has the constructor of the one in slot `hAt`, and whose message is the result of applying
/// the function in slot `fAt` to that handler's message, as `_VirtualDom_mapHandler` does in JavaScript.
///
/// Nothing is decoded and the function is not called here: that is left to the new handler's decoder. A GC point. `s`
/// has the same slots afterwards. Aborts if slot `hAt` does not hold a `Custom` object with one field and a constructor
/// index of at most `HANDLER_CUSTOM`.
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

/// Returns the handler in slot `hAt` with the taggers of the list in slot `taggersAt` composed into it, or the handler
/// itself if the list is empty. The last tagger in the list is the first to apply to a message, as `EV_TAGGERS`
/// describes. A GC point unless the list is empty. `s` has the same slots afterwards.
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

/// One member of an object that is being put together. Its key and value are in a `RootedSlots`, and those slots must
/// stay there for as long as the member is used.
struct Member {
    std::u16string key;  ///< A copy of the String in slot `keyAt`, for comparing.
    size_t keyAt;
    size_t valueAt;
};

/// The kinds of fact that are gathered in an object of their own: event handlers, styles, attributes, and attributes
/// with a namespace. Properties are not. The values index `kGroupKey`, and `G_COUNT` is the number of groups.
enum Group { G_EVENTS = 0, G_STYLES = 1, G_ATTRS = 2, G_NS_ATTRS = 3, G_COUNT = 4 };
/// The key under which the facts object holds the object of each `Group`, as in elm/virtual-dom.
constexpr const char* kGroupKey[G_COUNT] = {"a0", "a1", "a3", "a4"};

/// A member of the facts object itself: either one property, or the object of one group. A group's is made when the
/// first fact of the group is met, which fixes its place among the others.
struct Top {
    bool isGroup;
    Group group;    ///< Meaningful only if `isGroup`.
    Member member;  ///< The property. Empty if `isGroup`.
};

/// Returns the index in `ms` of the member whose key is `key`, or -1 if there is none.
long find(const std::vector<Member>& ms, const std::u16string& key) {
    for (size_t i = 0; i < ms.size(); ++i)
        if (ms[i].key == key) return static_cast<long>(i);
    return -1;
}

/// Gives the member `key` of `ms` the value in slot `valueAt`. A member that is there already keeps its place and its
/// key slot. Otherwise one is added at the end, and `key` must be the contents of the String in slot `keyAt`.
///
/// With `joinClass`, if both the old and the new value are Strings and the old one is not empty, the value is instead
/// the old one, a space and the new one. That String is pushed onto `s`, where it must stay, and this is then a GC
/// point. Nothing is pushed otherwise.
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

/// Pushes the JSON object for the list of facts in slot `listAt`: the "d" member of an element. It follows
/// `_VirtualDom_organizeFacts` in JavaScript, but joins two `className` values only if both are Strings. A GC point.
/// Aborts if an element of the list is not a `Custom` with the constructor index of a fact.
void pushFacts(RootedSlots& s, size_t listAt) {
    const size_t base = s.size();
    const size_t n = pushList(s, listAt);
    std::vector<Top> top;
    std::vector<Member> groups[G_COUNT];
    // Gives group `g` its place in `top`, unless it has one.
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
    // The pairs of the facts object, with each group made into an object first.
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

/// Pushes the JSON object for the node in slot `at`, and returns the number of nodes below it, which is 0 for a text
/// node. A GC point. Aborts if it meets a node or fact that is not a `Custom` with a constructor index from
/// `VirtualDomLayout.hpp`.
///
/// It calls itself for each child, and for the node inside an `Html.map`.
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
        // `buildArrayForm` needs the kids' objects in adjacent slots, so those are made before any kid is converted.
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
                // A `( key, node )` pair becomes {"$":"#2", "a":key, "b":node}.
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
        // `Nothing` is an embedded constant, for which `obj` returns null. The member is then left out, where
        // JavaScript's object has one that is undefined.
        if (obj(s[nsAt]) != nullptr) {
            pushStr(s, "f");
            // The address is taken after `pushStr`, which is a GC point.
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

/// Pushes the JSON object that `HtmlAsJson.attributeToJson` returns for the fact in slot `at`. A GC point. Aborts if
/// the slot does not hold a `Custom` with the constructor index of a fact.
///
/// The value of a property is wrapped in an object because the package's decoder looks for it there. An event handler
/// gets an object too, but the decoder has no case for its tag, "a0", and fails.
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

HPtr Elm_Kernel_HtmlAsJson_eventHandler(HPtr event) { return event; }

HPtr Elm_Kernel_HtmlAsJson_taggerFunction(HPtr tagger, HPtr value) {
    uint64_t arg = value.toBits();
    return eco_apply_closure(tagger, &arg, 1);
}

} // extern "C"
