//===- HtmlWriter.cpp - HTML serialization of native VirtualDom values ------===//
//
// Most functions here have a counterpart of the same name in `Html.Dom` (`system-kernel/src/Html/Dom.elm`), which helps
// when a change to one has to be made to the other.
//
// Most of the file is about the attributes of one element. Its facts (attributes, namespaced attributes, properties,
// styles and event handlers) are a list in which a name may occur more than once, and a fact is not always an attribute
// under its own name. The attributes are worked out by following what elm/virtual-dom does when it applies the same
// facts to a live element. As there, that takes two steps:
//
//   1. *Organizing* groups the facts by kind, combines those with the same name, and records the order in which to
//      apply them as a list of *slots*. One slot stands for all the styles, one for all the attributes, one for all the
//      namespaced attributes, and one for each property. A slot's place is that of the first fact that belongs to it.
//      (These slots have nothing to do with the slots of a heap object.)
//   2. *Applying* the slots in order sets and removes attributes. A property is *reflected*: its value decides what
//      happens to the attribute that corresponds to it, if there is one.
//
// The tree is walked with an explicit stack of work, not by recursion. An element's opening tag is written at once, and
// its closing tag is pushed beneath its children.
//
// The addresses and words of heap objects used here are not rooted. They stay good for the whole walk because nothing
// in this file allocates on the Elm heap or calls Elm code, and a change must keep it so. All working data is in C++
// memory.
//
//===----------------------------------------------------------------------===//

#include "HtmlWriter.hpp"
#include "VirtualDomLayout.hpp"
#include "../ExportHelpers.hpp"
#include "../json/JsonRead.hpp"
#include "allocator/HeapHelpers.hpp"
#include "allocator/KernelMaybe.hpp"
#include "allocator/StringOps.hpp"

#include <optional>
#include <utility>
#include <vector>

namespace Elm::Kernel::VirtualDom {

namespace {

/// Names with their values. Each name occurs once.
using Pairs = std::vector<std::pair<std::string, std::string>>;
/// Attribute names with their values, in output order. An attribute whose value is `std::nullopt` is written as a bare
/// name, except `style` in `Applied`, whose value is kept elsewhere.
using AttrList = std::vector<std::pair<std::string, std::optional<std::string>>>;

//===----------------------------------------------------------------------===//
// Heap reading. A word is turned into an address with `Export::toPtr`, because it may be an embedded constant or refer
// to a literal outside the heap.
//===----------------------------------------------------------------------===//

/// Returns the `Custom` object that the word `bits` refers to, or null if `bits` is an embedded constant or refers to
/// an object of another kind. The address is stale after an allocation on the Elm heap.
Custom* asCustom(uint64_t bits) {
    void* p = Export::toPtr(bits);
    if (p == nullptr || static_cast<Header*>(p)->tag != Tag_Custom) return nullptr;
    return static_cast<Custom*>(p);
}

/// Returns field `i` of `c` as a word, or that of a `Maybe String`'s `Nothing` if `c` has no such field. The field must
/// be boxed.
uint64_t field(Custom* c, u32 i) {
    if (i >= c->header.size) return Export::encode(alloc::shortNothing());
    return Export::encode(c->values[i].p);
}

/// Returns the Elm String `bits` as `StringOps::toStdString` encodes it. Any embedded constant gives the empty string.
/// `bits` must not refer to an object that is not a String, which is not checked.
std::string str(uint64_t bits) {
    return StringOps::toStdString(Export::toPtr(bits));
}

/// Returns the text of `s` if the `Maybe String` `bits` is `Just s`, and `std::nullopt` if it is `Nothing`.
std::optional<std::string> maybeStr(uint64_t bits) {
    const std::optional<HPointer> s = alloc::shortPayload(Export::decode(bits));
    if (!s) return std::nullopt;
    return str(Export::encode(*s));
}

//===----------------------------------------------------------------------===//
// Text helpers
//===----------------------------------------------------------------------===//

/// Returns whether the byte `c` is one that `isTokenBreaking` rejects in a tag name or, if `isAttribute` is set, in an
/// attribute name.
///
/// The bytes are the ASCII control characters, space, `"`, `'`, `<`, `>`, `/` and, for an attribute only, `=`. A byte
/// of a non-ASCII character is never one of them.
bool breaksToken(bool isAttribute, unsigned char c) {
    return c <= 0x20 || c == 0x7F || c == '"' || c == '\'' || c == '<' || c == '>' || c == '/' ||
           (isAttribute && c == '=');
}

/// Returns whether `name` is rejected as a tag name or, if `isAttribute` is set, as an attribute name: it is empty or
/// contains a byte for which `breaksToken` is true.
bool isTokenBreaking(bool isAttribute, const std::string& name) {
    if (name.empty()) return true;
    for (unsigned char c : name)
        if (breaksToken(isAttribute, c)) return true;
    return false;
}

/// Returns whether `c` is an ASCII capital letter.
bool isUpper(char c) { return c >= 'A' && c <= 'Z'; }

/// Returns the lowercase form of `c` if it is an ASCII capital letter, and `c` itself otherwise.
char lowerChar(char c) { return isUpper(c) ? static_cast<char>(c + 32) : c; }

/// Returns `s` with its ASCII capital letters in lower case and every other byte unchanged.
std::string asciiLower(const std::string& s) {
    std::string r = s;
    for (char& c : r) c = lowerChar(c);
    return r;
}

/// Returns whether `s` begins with `prefix`, which must be null-terminated and must not be null.
bool startsWith(const std::string& s, const char* prefix) {
    return s.rfind(prefix, 0) == 0;
}

/// Returns the CSS property name for the style name `key`, which may be written in camel case.
///
/// A name that contains `-`, or has no ASCII capital letter, is returned unchanged. `cssFloat` gives `float`. In any
/// other name each capital letter becomes `-` and its lowercase form, and a further `-` is put in front if the result
/// starts with `webkit-`, `moz-`, `ms-` or `o-`: `backgroundColor` gives `background-color`, and `webkitTransform`
/// gives `-webkit-transform`.
std::string cssName(const std::string& key) {
    bool anyUpper = false;
    for (char c : key)
        if (isUpper(c)) anyUpper = true;
    if (key.find('-') != std::string::npos || !anyUpper) return key;
    if (key == "cssFloat") return "float";
    std::string kebab;
    for (char c : key) {
        if (isUpper(c)) {
            kebab.push_back('-');
            kebab.push_back(lowerChar(c));
        } else {
            kebab.push_back(c);
        }
    }
    for (const char* p : {"webkit-", "moz-", "ms-", "o-"})
        if (startsWith(kebab, p)) return "-" + kebab;
    return kebab;
}

/// Appends `s` to `out` as the text of an element, with `&`, `<`, `>`, `"` and `'` written as character references.
void escapeText(const std::string& s, std::string& out) {
    for (char c : s) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&#039;"; break;
            default: out.push_back(c);
        }
    }
}

/// Appends `s` to `out` as the inside of a double-quoted attribute value, with `&`, `"`, `<` and `>` written as
/// character references. The quotes are not written, and `'` is not escaped, although `escapeText` escapes it.
void escapeAttr(const std::string& s, std::string& out) {
    for (char c : s) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '"': out += "&quot;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            default: out.push_back(c);
        }
    }
}

/// Appends `s`, the text of one text node directly in an HTML `style` element, to `out`: unescaped, except that each
/// `</` becomes `<\/`. A `</` that is split between two adjacent text nodes is not changed.
void rawText(const std::string& s, std::string& out) {
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '<' && i + 1 < s.size() && s[i + 1] == '/') {
            out += "<\\/";
            ++i;
        } else {
            out.push_back(s[i]);
        }
    }
}

//===----------------------------------------------------------------------===//
// Property values
//===----------------------------------------------------------------------===//

/// The JSON value of a property, reduced to what is needed to reflect it into an attribute.
///
/// `s`, `b` and `f` mean something only for `PString`, `PBool` and `PNumber`. `PCompound` stands for an array or an
/// object, whose contents are not kept.
struct PropValue {
    enum Kind { PString, PBool, PNumber, PNull, PCompound } kind = PNull;
    std::string s;
    bool b = false;
    double f = 0.0;
};

/// Returns the `PropValue` of the `Json.Value` whose word is `json`. What `JsonRead::view` calls null is `PNull`.
PropValue propValue(uint64_t json) {
    JsonRead::View v = JsonRead::view(json);
    PropValue p;
    switch (v.kind) {
        case JsonRead::Kind::String:
            p.kind = PropValue::PString;
            p.s = StringOps::toStdString(v.string);
            break;
        case JsonRead::Kind::Bool:
            p.kind = PropValue::PBool;
            p.b = v.boolean;
            break;
        case JsonRead::Kind::Number:
            p.kind = PropValue::PNumber;
            p.f = v.number;
            break;
        case JsonRead::Kind::Null:
            p.kind = PropValue::PNull;
            break;
        case JsonRead::Kind::Array:
        case JsonRead::Kind::Object:
            p.kind = PropValue::PCompound;
            break;
    }
    return p;
}

/// Returns what JavaScript's `String(v)` gives, or `std::nullopt` for an array or an object.
std::optional<std::string> jsString(const PropValue& v) {
    switch (v.kind) {
        case PropValue::PString: return v.s;
        case PropValue::PBool: return std::string(v.b ? "true" : "false");
        case PropValue::PNumber: {
            char buf[32];
            size_t n = StringOps::formatFloatShortest(v.f, buf);
            return std::string(buf, n);
        }
        case PropValue::PNull: return std::string("null");
        case PropValue::PCompound: return std::nullopt;
    }
    return std::nullopt;
}

/// Returns whether JavaScript treats `v` as true in a condition. The empty string, `false`, zero, NaN and null are not
/// true. An array or an object is, even if it is empty.
bool truthy(const PropValue& v) {
    switch (v.kind) {
        case PropValue::PString: return !v.s.empty();
        case PropValue::PBool: return v.b;
        case PropValue::PNumber: return v.f != 0 && v.f == v.f;   // NaN is not equal to itself
        case PropValue::PNull: return false;
        case PropValue::PCompound: return true;
    }
    return false;
}

/// Returns the text that `jsString` gives for `v`, or the empty string for an array or an object.
std::string jsStringOrEmpty(const PropValue& v) {
    std::optional<std::string> s = jsString(v);
    return s ? *s : std::string();
}

//===----------------------------------------------------------------------===//
// Helpers for organizing facts
//===----------------------------------------------------------------------===//

/// Returns the value of the first entry of `entries` named `key`, or null if there is none. The pointer is valid until
/// `entries` is next changed.
template <typename V>
const V* lookup(const std::string& key, const std::vector<std::pair<std::string, V>>& entries) {
    for (const auto& e : entries)
        if (e.first == key) return &e.second;
    return nullptr;
}

/// Sets the value of the first entry of `entries` named `key` to `value`. If there is none, adds one at the end. An
/// entry whose value is replaced keeps its place.
template <typename V>
void upsert(const std::string& key, V value, std::vector<std::pair<std::string, V>>& entries) {
    for (auto& e : entries) {
        if (e.first == key) {
            e.second = std::move(value);
            return;
        }
    }
    entries.emplace_back(key, std::move(value));
}

/// Returns the class lists `old` and `neu` joined by a space, or `neu` alone if `old` is empty.
std::string joinClass(const std::string& old, const std::string& neu) {
    if (old.empty()) return neu;
    return old + " " + neu;
}

/// One step in applying the facts of an element.
///
/// A `PropSlot` stands for one property. A slot of any other kind stands for every fact of that kind, which `Organized`
/// holds, and an element has at most one of each.
struct Slot {
    enum Kind { StyleSlot, AttrSlot, AttrNSSlot, PropSlot } kind;
    std::string key;     ///< The property name. Empty unless `kind` is `PropSlot`.
    PropValue value;     ///< The property's value. Meaningful only if `kind` is `PropSlot`.
};

/// Adds a slot of kind `kind` at the end of `slots`, unless there is one already. `kind` must not be `PropSlot`.
void addSlot(Slot::Kind kind, std::vector<Slot>& slots) {
    for (const Slot& s : slots)
        if (s.kind == kind) return;
    slots.push_back(Slot{kind, {}, {}});
}

/// Records in `slots` that the property `key` has the value `value`.
///
/// If the property has no slot yet, one is added at the end. Otherwise its slot stays where it is and `value` replaces
/// the old value, except that for `className` the texts that `jsStringOrEmpty` gives for the two are joined by
/// `joinClass`.
void upsertProp(const std::string& key, const PropValue& value, std::vector<Slot>& slots) {
    for (Slot& s : slots) {
        if (s.kind == Slot::PropSlot && s.key == key) {
            if (key == "className") {
                PropValue joined;
                joined.kind = PropValue::PString;
                joined.s = joinClass(jsStringOrEmpty(s.value), jsStringOrEmpty(value));
                s.value = joined;
            } else {
                s.value = value;
            }
            return;
        }
    }
    slots.push_back(Slot{Slot::PropSlot, key, value});
}

//===----------------------------------------------------------------------===//
// Resolving the facts of an element: organizing them, then applying the slots
//===----------------------------------------------------------------------===//

/// The facts of one element after organizing: the slots in the order to apply them, and the styles, attributes and
/// namespaced attributes that three kinds of slot stand for. Properties are in their slots.
///
/// Names are as the facts give them, before any change of case or conversion to CSS form.
struct Organized {
    std::vector<Slot> slots;
    Pairs styles;
    Pairs attrs;
    Pairs attrsNS;
};

/// The attributes of one element while its slots are being applied.
///
/// The value of a `style` attribute is kept apart from `attrs`, where its entry is `std::nullopt` and only marks its
/// place. The value is `styleRaw`, the text of the last `style` attribute set, followed by the declarations in
/// `styleProps`.
struct Applied {
    AttrList attrs;
    std::string styleRaw;
    Pairs styleProps;                          ///< CSS property names and values.
    std::optional<std::string> textareaValue;  ///< As in `Resolved`.
};

/// What the facts of one element come to: the attributes of its opening tag, in order, and the text that a `value`
/// property gives a `textarea`.
struct Resolved {
    AttrList attrs;
    /// The text that a `value` property gives a `textarea`. Empty for any other element, for a `textarea` with no such
    /// property, and when the property's value is an array or an object.
    std::optional<std::string> textareaValue;
};

/// How a property is written as an attribute.
enum class ReflectKind { AsString, AsBool, AsValue, NoReflect };

/// How one property is written, and as which attribute.
///
/// `AsString` writes the property's value as text, and changes nothing for an array or an object. `AsBool` writes a
/// bare name if the value is true to JavaScript, and removes the attribute otherwise. `AsValue` is for the property
/// `value`, whose effect depends on the element. `NoReflect` writes nothing.
struct Reflect {
    ReflectKind kind;
    const char* name;  ///< The attribute's name, a string literal. Null for `AsValue` and `NoReflect`.
};

/// Returns how the property `key` is written as an attribute. Case matters in `key`: `classname` is not `className`.
/// Apart from `value`, a property that is not in the tables below is not written.
Reflect reflection(const std::string& key) {
    static const std::pair<const char*, const char*> renamedString[] = {
        {"className", "class"},        {"htmlFor", "for"},         {"httpEquiv", "http-equiv"},
        {"acceptCharset", "accept-charset"}, {"accessKey", "accesskey"}, {"useMap", "usemap"},
        {"contentEditable", "contenteditable"}, {"spellcheck", "spellcheck"}};
    static const std::pair<const char*, const char*> renamedBool[] = {
        {"isMap", "ismap"}, {"noValidate", "novalidate"}, {"readOnly", "readonly"}};
    static const char* sameNameString[] = {
        "accept", "action", "align", "alt", "autocomplete", "cite", "coords", "dir", "download",
        "dropzone", "enctype", "headers", "href", "hreflang", "id", "kind", "label", "lang", "max",
        "method", "min", "name", "pattern", "ping", "placeholder", "poster", "preload", "sandbox",
        "scope", "shape", "span", "src", "srcdoc", "srclang", "start", "step", "target", "title",
        "type", "wrap"};
    static const char* sameNameBool[] = {
        "autofocus", "autoplay", "checked", "controls", "default", "disabled", "hidden", "loop",
        "multiple", "required", "reversed", "selected"};

    for (const auto& r : renamedString)
        if (key == r.first) return {ReflectKind::AsString, r.second};
    for (const auto& r : renamedBool)
        if (key == r.first) return {ReflectKind::AsBool, r.second};
    if (key == "value") return {ReflectKind::AsValue, nullptr};
    for (const char* n : sameNameString)
        if (key == n) return {ReflectKind::AsString, n};
    for (const char* n : sameNameBool)
        if (key == n) return {ReflectKind::AsBool, n};
    return {ReflectKind::NoReflect, nullptr};
}

/// Adds to `o` the fact whose word is `factBits`.
///
/// A fact replaces an earlier one of the same kind and name, but keeps its place. The exceptions are the attribute
/// `class` and the property `className`, whose values are joined by `joinClass`. The namespace of a namespaced
/// attribute is not part of its name and is not kept. An event handler is ignored, and so is a word that does not
/// refer to a `Custom` object or refers to one whose constructor index is not a fact's.
void organizeFact(uint64_t factBits, Organized& o) {
    Custom* f = asCustom(factBits);
    if (f == nullptr) return;
    switch (f->ctor) {
        case FACT_ATTRIBUTE: {
            std::string k = str(field(f, FACT_KEY));
            std::string v = str(field(f, FACT_VALUE));
            addSlot(Slot::AttrSlot, o.slots);
            const std::string* old = (k == "class") ? lookup(k, o.attrs) : nullptr;
            if (old != nullptr) upsert(k, joinClass(*old, v), o.attrs);
            else upsert(k, v, o.attrs);
            return;
        }
        case FACT_ATTRIBUTE_NS:
            addSlot(Slot::AttrNSSlot, o.slots);
            upsert(str(field(f, NS_KEY)), str(field(f, NS_VALUE)), o.attrsNS);
            return;
        case FACT_STYLE:
            addSlot(Slot::StyleSlot, o.slots);
            upsert(str(field(f, FACT_KEY)), str(field(f, FACT_VALUE)), o.styles);
            return;
        case FACT_PROPERTY:
            upsertProp(str(field(f, FACT_KEY)), propValue(field(f, FACT_VALUE)), o.slots);
            return;
        default:
            return;   // `FACT_EVENT`, or an index that is not a fact's
    }
}

/// Sets the attribute `name` of `st` to `value`, where `std::nullopt` means a bare name. A name that `isTokenBreaking`
/// rejects is ignored.
///
/// Setting `style` replaces the whole style: the text set before and the declarations made so far are dropped.
void setAttr(const std::string& name, std::optional<std::string> value, Applied& st) {
    if (isTokenBreaking(true, name)) return;
    if (name == "style") {
        upsert(std::string("style"), std::optional<std::string>(), st.attrs);
        st.styleRaw = value ? *value : std::string();
        st.styleProps.clear();
        return;
    }
    upsert(name, std::move(value), st.attrs);
}

/// Removes the attribute `name` from `st`, if it is there.
void removeAttr(const std::string& name, Applied& st) {
    AttrList kept;
    for (auto& e : st.attrs)
        if (e.first != name) kept.push_back(std::move(e));
    st.attrs = std::move(kept);
}

/// Sets the style `key` of `st` to `value`, or removes it if `value` is empty.
///
/// `key` is converted by `cssName`. Setting a style adds a `style` attribute if there is none. Removing one does not
/// remove the attribute.
void setStyle(const std::string& key, const std::string& value, Applied& st) {
    std::string name = cssName(key);
    if (value.empty()) {
        Pairs kept;
        for (auto& e : st.styleProps)
            if (e.first != name) kept.push_back(std::move(e));
        st.styleProps = std::move(kept);
        return;
    }
    upsert(name, value, st.styleProps);
    if (lookup(std::string("style"), st.attrs) == nullptr)
        st.attrs.emplace_back("style", std::nullopt);
}

/// Sets the attribute `name` of `st` to the text of `value`. An array or an object changes nothing.
void setString(const std::string& name, const PropValue& value, Applied& st) {
    std::optional<std::string> s = jsString(value);
    if (s) setAttr(name, std::move(s), st);
}

/// Applies the property `key` with the value `value` to `st`, for an element whose lowercase tag is `lowerTag`.
///
/// On a `textarea` the property `value` only sets `st.textareaValue`, and on a `select` it is ignored. On any other
/// element `setString` sets the attribute `value` from it.
void reflectProp(const std::string& lowerTag, const std::string& key, const PropValue& value,
                 Applied& st) {
    Reflect r = reflection(key);
    switch (r.kind) {
        case ReflectKind::AsString:
            setString(r.name, value, st);
            return;
        case ReflectKind::AsBool:
            if (truthy(value)) setAttr(r.name, std::nullopt, st);
            else removeAttr(r.name, st);
            return;
        case ReflectKind::AsValue:
            if (lowerTag == "textarea") st.textareaValue = jsString(value);
            else if (lowerTag == "select") return;
            else setString("value", value, st);
            return;
        case ReflectKind::NoReflect:
            return;
    }
}

/// Applies to `st` the facts that `slot`, one of the slots of `o`, stands for.
///
/// `isHtml` says that the element has no namespace. The names of its attributes, but not of its namespaced attributes,
/// are then written in lower case.
void applySlot(bool isHtml, const std::string& lowerTag, const Organized& o, const Slot& slot,
               Applied& st) {
    switch (slot.kind) {
        case Slot::StyleSlot:
            for (const auto& e : o.styles) setStyle(e.first, e.second, st);
            return;
        case Slot::AttrSlot:
            for (const auto& e : o.attrs) setAttr(isHtml ? asciiLower(e.first) : e.first, e.second, st);
            return;
        case Slot::AttrNSSlot:
            for (const auto& e : o.attrsNS) setAttr(e.first, e.second, st);
            return;
        case Slot::PropSlot:
            reflectProp(lowerTag, slot.key, slot.value, st);
            return;
    }
}

/// Returns `attr`, an entry of `st.attrs`, with the value it is written with.
///
/// Only `style` changes. Its value is `st.styleRaw` followed by each declaration of `st.styleProps` as `name:value;`. A
/// `;` is put between the two if neither is empty and the text does not end in one.
std::pair<std::string, std::optional<std::string>>
finishStyle(const Applied& st, const std::pair<std::string, std::optional<std::string>>& attr) {
    if (attr.first != "style") return attr;
    std::string props;
    for (const auto& e : st.styleProps) props += e.first + ":" + e.second + ";";
    if (props.empty() || st.styleRaw.empty() || st.styleRaw.back() == ';')
        return {attr.first, st.styleRaw + props};
    return {attr.first, st.styleRaw + ";" + props};
}

/// Returns what the list of facts whose word is `facts` comes to, for an element whose lowercase tag is `lowerTag`.
/// `isHtml` says that the element has no namespace.
///
/// `textareaValue` does not depend on `isHtml`: a `textarea` with a namespace can have one too.
Resolved resolve(bool isHtml, const std::string& lowerTag, uint64_t facts) {
    Organized organized;
    for (alloc::ListCursor c(Export::decode(facts)); !c.done(); c.next())
        organizeFact(Export::encode(c.current().p), organized);
    Applied applied;
    for (const Slot& slot : organized.slots) applySlot(isHtml, lowerTag, organized, slot, applied);
    Resolved r;
    r.attrs.reserve(applied.attrs.size());
    for (const auto& a : applied.attrs) r.attrs.push_back(finishStyle(applied, a));
    r.textareaValue = applied.textareaValue;
    return r;
}

//===----------------------------------------------------------------------===//
// Rendering
//===----------------------------------------------------------------------===//

/// Returns whether `lowerTag` is the lowercase tag of an HTML void element, which is written without content or a
/// closing tag.
bool isVoidElement(const std::string& lowerTag) {
    static const char* voids[] = {"area", "base", "br", "col", "embed", "hr", "img",
                                  "input", "link", "meta", "source", "track", "wbr"};
    for (const char* v : voids)
        if (lowerTag == v) return true;
    return false;
}

/// Appends each of `attrs` to `out` as ` name="value"`, or as ` name` if it has no value.
void renderAttrs(const AttrList& attrs, std::string& out) {
    for (const auto& a : attrs) {
        out.push_back(' ');
        out += a.first;
        if (a.second) {
            out += "=\"";
            escapeAttr(*a.second, out);
            out.push_back('"');
        }
    }
}

/// One step of writing that is still to do: appending `text`, which is already HTML, if `emit` is set, and otherwise
/// writing the node whose word is `node`.
///
/// If `raw` is set and the node is a text node, it is directly in an HTML `style` element and is written by `rawText`.
/// `node` is not rooted.
struct Work {
    bool emit;
    bool raw;
    uint64_t node;
    std::string text;
};

/// Pushes a step for each node of `kids` onto `work`, so that the first of them is popped first.
void pushVisits(std::vector<Work>& work, bool raw, const std::vector<uint64_t>& kids) {
    for (size_t i = kids.size(); i-- > 0;) work.push_back(Work{false, raw, kids[i], {}});
}

/// Appends the opening tag of the element `el` to `out`, and pushes its children and its closing tag onto `work`.
///
/// If `keyed` is set, each child is a `(key, node)` tuple, and one that is not a tuple is skipped. Three kinds of
/// element are written differently:
///
/// - An element whose tag `isTokenBreaking` rejects is replaced by its children.
/// - An HTML void element has only its opening tag.
/// - An HTML `textarea` whose facts give it a `textareaValue` has that text as its content, and its children are
///   dropped. All of it is appended to `out` at once.
///
/// The children of an HTML `style` element are pushed with `raw` set.
void expand(Custom* el, bool keyed, std::vector<Work>& work, std::string& out) {
    std::optional<std::string> ns = maybeStr(field(el, EL_NS));
    std::string tag = str(field(el, EL_TAG));
    std::vector<uint64_t> kids;
    for (alloc::ListCursor c(Export::decode(field(el, EL_KIDS))); !c.done(); c.next()) {
        uint64_t kid = Export::encode(c.current().p);
        if (keyed) {
            void* t = Export::toPtr(kid);
            if (t == nullptr || static_cast<Header*>(t)->tag != Tag_Tuple2) continue;
            kid = Export::encode(static_cast<Tuple2*>(t)->b.p);
        }
        kids.push_back(kid);
    }

    if (isTokenBreaking(false, tag)) {
        pushVisits(work, false, kids);
        return;
    }
    std::string lowerTag = asciiLower(tag);
    bool isHtml = !ns.has_value();
    Resolved resolved = resolve(isHtml, lowerTag, field(el, EL_FACTS));

    out.push_back('<');
    out += tag;
    renderAttrs(resolved.attrs, out);
    out.push_back('>');

    if (isHtml && isVoidElement(lowerTag)) return;
    if (isHtml && lowerTag == "textarea" && resolved.textareaValue) {
        escapeText(*resolved.textareaValue, out);
        out += "</" + tag + ">";
        return;
    }
    work.push_back(Work{true, false, 0, "</" + tag + ">"});
    pushVisits(work, isHtml && lowerTag == "style", kids);
}

} // namespace

void writeHtml(uint64_t nodeBits, std::string& out) {
    std::vector<Work> work;
    work.push_back(Work{false, false, nodeBits, {}});
    while (!work.empty()) {
        Work w = std::move(work.back());
        work.pop_back();
        if (w.emit) {
            out += w.text;
            continue;
        }
        Custom* n = asCustom(w.node);
        if (n == nullptr) continue;
        switch (n->ctor) {
            case NODE_TEXT:
                if (w.raw) rawText(str(field(n, TEXT_STRING)), out);
                else escapeText(str(field(n, TEXT_STRING)), out);
                break;
            case NODE_MAPPED:
                work.push_back(Work{false, w.raw, field(n, MAPPED_NODE), {}});
                break;
            case NODE_ELEMENT:
                expand(n, false, work, out);
                break;
            case NODE_KEYED_ELEMENT:
                expand(n, true, work, out);
                break;
            default:
                break;
        }
    }
}

} // namespace Elm::Kernel::VirtualDom
