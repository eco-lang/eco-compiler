//===- JsonTape.hpp - Parsed JSON off the Elm heap -------------------------===//
//
// JSON sometimes has to be read where there is no Elm heap, such as before the heap is set up or on a thread that has
// none, or by code that must allocate on the heap while it reads. This component holds a parsed JSON document in
// ordinary C++ memory, which no collection moves.
//
// The text is read by `JsonLex`, the parser behind `Json.Decode.decodeString` in the native kernel, so the two share
// one grammar and agree on which numbers are integers.
//
// A `Document` is a *tape*: one flat vector of `Node`s that refer to each other by index. Each value is a node. An
// array's children are its elements. An object's children are *member nodes*, one per member, each holding a key and
// leading to the member's value. Nothing here recurses, so nesting depth does not use up the call stack.
//
// Strings and keys are UTF-8, with one extension: an unpaired surrogate, which a `\uXXXX` escape can produce, is kept
// as the three bytes that UTF-8's scheme would give it (this form is called WTF-8). An object keeps its members in the
// order they were added, which for parsed text is text order, repeated keys included. `Document::member` finds the last
// member with a key, whose value is the one `JSON.parse` keeps.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JSON_TAPE_H
#define ECO_JSON_TAPE_H

#include "JsonLex.hpp"

#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace Elm::JsonTape {

/// What a `Node` holds. For parsed text, `JsonLex.hpp` says which numbers are an `Int` and which a `Float`.
///
/// A member node also has type `Null`, so the type alone does not tell it from a null value.
enum class Type : uint8_t { Null, Bool, Int, Float, String, Array, Object };

/// The index that stands for no node: the end of a list of children, or a search that found nothing.
constexpr uint32_t kNone = 0xFFFFFFFFu;

/// One value of a document, or one member of an object.
///
/// `type` says which of `boolean`, `integer`, `number` and `text` holds the value; the others keep their defaults. A
/// member node has type `Null`, its key in `text`, and its value's index in `first`. Indexes are into
/// `Document::nodes`.
struct Node {
    Type type = Type::Null;
    bool boolean = false;
    int64_t integer = 0;
    double number = 0.0;
    std::string text;            ///< A String's text, or a member node's key.
    uint32_t first = kNone;      ///< An Array's or Object's first child, or a member node's value.
    uint32_t next = kNone;       ///< The next element or member node, if this is one and not the last.
    uint32_t count = 0;          ///< An Array's or Object's number of children, repeated keys included.
};

/// A JSON document in C++ memory, filled by `parse` or through a `Builder`.
///
/// It owns all its text, and a copy is independent of the original. Before it is filled, and after a failed `parse`, it
/// has no nodes. Once it has been filled, node 0 is the root.
///
/// Adding a node, parsing again or destroying the document invalidates every reference to a node or its text. An index
/// stays good while nodes are only added.
///
/// A document uses no Elm heap and has no lock. It must not be changed on one thread while another uses it.
class Document {
public:
    std::vector<Node> nodes;  ///< Node 0 is the root. The order of the others means nothing; follow their links.

    /// Replaces the document with the one parsed from the `n` bytes of UTF-8 at `text`, and returns whether that
    /// succeeded. `text` may be null if `n` is 0, which is an error like any text without a value.
    ///
    /// On failure the document is left empty and `error` says why, as `JsonLex::Parser::parse` describes, with
    /// positions in bytes. On success `error` is unchanged. The C locale must be as `JsonLex::Parser` requires.
    bool parse(const char* text, size_t n, std::string& error) {
        nodes.clear();
        Builder sink{*this};
        if (!JsonLex::parseBytes(reinterpret_cast<const uint8_t*>(text), n, JsonLex::Utf8::Yes, sink, error)) {
            nodes.clear();
            return false;
        }
        return true;
    }

    /// A `JsonLex` sink that adds what it is told to a document. Code that has JSON in another form may also call it
    /// directly to fill a document.
    ///
    /// The document must be empty at the start and must outlive the builder. The calls must describe one value, in the
    /// order `JsonLex::Parser` sets out: a key before each member's value, and an end for each beginning. Nothing
    /// checks this. The functions that return `bool` always return true, since this sink never refuses.
    ///
    /// Code that gives a builder to `JsonLex` itself must clear the document if the parse fails, since it may be left
    /// partly filled.
    struct Builder {
        Document& d;  ///< The document being filled. It belongs to the caller and must outlive the builder.
        /// An array or object that has begun and not ended.
        struct Open {
            uint32_t node;
            uint32_t last;  ///< Its last child so far, a member node in an object. `kNone` if it has none.
        };
        std::vector<Open> open;  ///< Innermost last.
        std::string key;         ///< The key given for the next value, if that is a member's.
        bool haveKey = false;    ///< Not used.

        /// Adds the value `n` as the next child of the innermost open container, or as the root if none is open, and
        /// returns its index. In an object it takes `key` and adds a member node as well.
        uint32_t add(Node n) {
            const uint32_t idx = static_cast<uint32_t>(d.nodes.size());
            d.nodes.push_back(std::move(n));
            if (open.empty()) return idx;
            Open& o = open.back();
            Node& parent = d.nodes[o.node];
            uint32_t attach = idx;
            if (parent.type == Type::Object) {
                Node m;
                m.text = std::move(key);
                m.first = idx;
                attach = static_cast<uint32_t>(d.nodes.size());
                d.nodes.push_back(std::move(m));
            }
            // Not `parent`, which dangles if adding the member node moved the nodes.
            Node& p = d.nodes[o.node];
            if (o.last == kNone) p.first = attach;
            else d.nodes[o.last].next = attach;
            o.last = attach;
            p.count++;
            return idx;
        }
        /// Adds a null.
        bool onNull() { add(Node{}); return true; }
        /// Adds a Bool.
        bool onBool(bool b) {
            Node n;
            n.type = Type::Bool;
            n.boolean = b;
            add(std::move(n));
            return true;
        }
        /// Adds an Int.
        bool onInt(int64_t v) {
            Node n;
            n.type = Type::Int;
            n.integer = v;
            add(std::move(n));
            return true;
        }
        /// Adds a Float. It may be an infinity or NaN, which `print` writes as `null`.
        bool onFloat(double v) {
            Node n;
            n.type = Type::Float;
            n.number = v;
            add(std::move(n));
            return true;
        }
        /// Adds a String with a copy of the text of `s`.
        bool onString(const JsonLex::Str& s) {
            Node n;
            n.type = Type::String;
            n.text = toUtf8(s);
            add(std::move(n));
            return true;
        }
        /// Sets the key of the member whose value comes next, copying the text of `s`.
        bool onKey(const JsonLex::Str& s) {
            key = toUtf8(s);
            return true;
        }
        /// Adds a String whose text is already UTF-8, with any unpaired surrogate as its three bytes. The text is not
        /// checked.
        bool onStringUtf8(std::string text) {
            Node n;
            n.type = Type::String;
            n.text = std::move(text);
            add(std::move(n));
            return true;
        }
        /// Sets the key of the member whose value comes next, from text in the form `onStringUtf8` takes.
        bool onKeyUtf8(std::string text) {
            key = std::move(text);
            return true;
        }
        /// Adds an empty Array and opens it, so that the values that follow become its elements.
        bool beginArray() {
            Node n;
            n.type = Type::Array;
            open.push_back(Open{add(std::move(n)), kNone});
            return true;
        }
        /// Closes the innermost open container, which must be an Array.
        bool endArray() { open.pop_back(); return true; }
        /// Adds an empty Object and opens it, so that the keys and values that follow become its members.
        bool beginObject() {
            Node n;
            n.type = Type::Object;
            open.push_back(Open{add(std::move(n)), kNone});
            return true;
        }
        /// Closes the innermost open container, which must be an Object.
        bool endObject() { open.pop_back(); return true; }
    };

    /// Returns the root. The document must not be empty. The reference is valid until a node is added, the document is
    /// parsed again or it is destroyed.
    const Node& root() const { return nodes[0]; }
    /// Returns node `i`, which must exist: `kNone` is not allowed. The reference is valid for as long as one from
    /// `root`.
    const Node& at(uint32_t i) const { return nodes[i]; }

    /// Returns the index of the value of the last member of `obj` named `name`, or `kNone` if there is none. `obj` must
    /// be an Object of this document. Every member is looked at.
    uint32_t member(const Node& obj, const std::string& name) const {
        uint32_t found = kNone;
        for (uint32_t c = obj.first; c != kNone; c = nodes[c].next)
            if (nodes[c].text == name) found = nodes[c].first;
        return found;
    }

    /// Calls `f(key, valueIndex)` for each member of `obj`, in the order they were added, repeated keys included.
    /// `obj` must be an Object of this document.
    ///
    /// `key` is a `const std::string&` into the document, valid for as long as a reference from `root`. `f` must not
    /// change the document.
    template <class F>
    void forEachMember(const Node& obj, F&& f) const {
        for (uint32_t c = obj.first; c != kNone; c = nodes[c].next) f(nodes[c].text, nodes[c].first);
    }

    /// Returns the index of element `i` of `arr`, counting from 0, or `kNone` if it has too few. `arr` must be an Array
    /// of this document. The elements before `i` are stepped through one by one.
    uint32_t element(const Node& arr, uint32_t i) const {
        uint32_t c = arr.first;
        while (c != kNone && i > 0) {
            c = nodes[c].next;
            --i;
        }
        return c;
    }

    /// Returns JSON text for the value at node `i`, which must exist and not be a member node.
    ///
    /// The layout is that of `JSON.stringify(value, null, indent)`, except that `indent` has no upper limit: above 0,
    /// each element and member has a line of its own; otherwise there is no whitespace. Members are written in the
    /// order they were added, repeated keys included. Strings are escaped as `JSON.stringify` does it, with an unpaired
    /// surrogate as a `\u` escape.
    ///
    /// Numbers can differ from JavaScript's. An Int is written in full. A Float is written in C's `%g` form with the
    /// fewest significant digits that read back as the same value, so 100.0 gives `1e+02` and negative zero gives `-0`.
    /// An infinity or NaN gives `null`. The decimal point of the current C locale must be `.`, as in the "C" locale.
    ///
    /// Once the text is longer than `limit` bytes, no further value is begun and the text so far is returned. It can
    /// therefore exceed `limit`, by a whole string for example, and is then usually not complete JSON.
    std::string print(uint32_t i, int indent, size_t limit = SIZE_MAX) const {
        std::string out;
        // An array or object being written. `child` is its next child to write, or `kNone`.
        struct Frame {
            uint32_t child;
            bool obj;
            bool firstDone;
        };
        std::vector<Frame> stack;
        // Starts a new line indented for `depth` open containers, if the output is indented at all.
        auto newline = [&](size_t depth) {
            if (indent <= 0) return;
            out.push_back('\n');
            out.append(static_cast<size_t>(indent) * depth, ' ');
        };
        uint32_t cur = i;
        for (;;) {
            if (out.size() > limit) return out;
            const Node& n = nodes[cur];
            switch (n.type) {
            case Type::Null: out += "null"; break;
            case Type::Bool: out += n.boolean ? "true" : "false"; break;
            case Type::Int: {
                char buf[24];
                auto [e, ec] = std::to_chars(buf, buf + sizeof(buf), n.integer);
                (void)ec;
                out.append(buf, e);
                break;
            }
            case Type::Float: {
                if (!std::isfinite(n.number)) {
                    out += "null";
                } else {
                    char buf[40];
                    std::snprintf(buf, sizeof buf, "%.17g", n.number);
                    // At most 17 digits are needed to read any double back exactly.
                    for (int p = 1; p <= 17; ++p) {
                        char t[40];
                        std::snprintf(t, sizeof t, "%.*g", p, n.number);
                        if (std::strtod(t, nullptr) == n.number) {
                            std::snprintf(buf, sizeof buf, "%s", t);
                            break;
                        }
                    }
                    out += buf;
                }
                break;
            }
            case Type::String: quote(n.text, out); break;
            case Type::Array:
            case Type::Object:
                if (n.count == 0) {
                    out += n.type == Type::Array ? "[]" : "{}";
                } else {
                    out.push_back(n.type == Type::Array ? '[' : '{');
                    stack.push_back(Frame{n.first, n.type == Type::Object, false});
                }
                break;
            }
            for (;;) {
                if (stack.empty()) return out;
                Frame& f = stack.back();
                if (f.child == kNone) {
                    const bool obj = f.obj;
                    stack.pop_back();
                    newline(stack.size());
                    out.push_back(obj ? '}' : ']');
                    continue;
                }
                if (f.firstDone) out.push_back(',');
                f.firstDone = true;
                newline(stack.size());
                cur = f.child;
                if (f.obj) {
                    quote(nodes[cur].text, out);
                    out += indent > 0 ? ": " : ":";
                    f.child = nodes[cur].next;
                    cur = nodes[cur].first;
                } else {
                    f.child = nodes[cur].next;
                }
                break;
            }
        }
    }

private:
    /// Appends `s` to `out` as a JSON string literal.
    ///
    /// The three bytes of an encoded surrogate become a `\u` escape. They are recognised by the first two, 0xED and a
    /// byte of at least 0xA0; the third is not checked. Other text that is not valid UTF-8 is copied as it is.
    static void quote(const std::string& s, std::string& out) {
        static const char hex[] = "0123456789abcdef";
        out.push_back('"');
        for (size_t i = 0; i < s.size(); ++i) {
            const unsigned char c = static_cast<unsigned char>(s[i]);
            switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            default:
                if (c < 0x20) {
                    out += "\\u00";
                    out.push_back(hex[c >> 4]);
                    out.push_back(hex[c & 0xF]);
                } else if (c == 0xED && i + 2 < s.size() && static_cast<unsigned char>(s[i + 1]) >= 0xA0) {
                    const unsigned u = 0xD000u | ((static_cast<unsigned char>(s[i + 1]) & 0x3Fu) << 6) |
                                       (static_cast<unsigned char>(s[i + 2]) & 0x3Fu);
                    out += "\\u";
                    for (int sh = 12; sh >= 0; sh -= 4) out.push_back(hex[(u >> sh) & 0xF]);
                    i += 2;
                } else {
                    out.push_back(static_cast<char>(c));
                }
            }
        }
        out.push_back('"');
    }

    /// Appends the code point `cp` to `out` as UTF-8. A surrogate is given the three bytes of its range, although UTF-8
    /// proper has no form for it.
    static void appendUtf8(uint32_t cp, std::string& out) {
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }

    /// Returns the text of `s` as UTF-8, joining surrogate pairs and keeping an unpaired surrogate as three bytes.
    static std::string toUtf8(const JsonLex::Str& s) {
        if (s.isBytes) return std::string(reinterpret_cast<const char*>(s.bytes), s.len);
        std::string out;
        out.reserve(s.len);
        for (size_t i = 0; i < s.len; ++i) {
            uint32_t u = s.units[i];
            if (u >= 0xD800 && u <= 0xDBFF && i + 1 < s.len && s.units[i + 1] >= 0xDC00 && s.units[i + 1] <= 0xDFFF) {
                u = 0x10000 + ((u - 0xD800) << 10) + (s.units[i + 1] - 0xDC00);
                ++i;
            }
            appendUtf8(u, out);
        }
        return out;
    }

};

}  // namespace Elm::JsonTape

#endif  // ECO_JSON_TAPE_H
