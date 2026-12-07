//===- JsonTape.hpp - Parsed JSON off the Elm heap -------------------------===//
//
// A parsed JSON document held in C++ memory, for code that runs without the Elm heap or on another thread:
// the port and flags payload check (`eco_json_check_payload`) and heap configuration files
// (runtime/src/allocator/HeapConfigJson.cpp). It is filled by the shared lexer (JsonLex.hpp) from host UTF-8,
// so it parses exactly what `Json.Decode.decodeString` parses. plans/json-value-native-representation.md.
//
// The document is one flat vector of nodes linked by index (no recursion anywhere, so any nesting depth is
// fine). Strings and keys are UTF-8; a lone surrogate from a `\uXXXX` escape is kept as its three WTF-8
// bytes. An object keeps its members in text order, repeats included; `member` finds the last, as
// `JSON.parse` keeps the last value.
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

enum class Type : uint8_t { Null, Bool, Int, Float, String, Array, Object };

constexpr uint32_t kNone = 0xFFFFFFFFu;

struct Node {
    Type type = Type::Null;
    bool boolean = false;
    int64_t integer = 0;
    double number = 0.0;
    std::string text;            // a String's text, or a member's key
    uint32_t first = kNone;      // an Array's or Object's first child
    uint32_t next = kNone;       // the next sibling
    uint32_t count = 0;          // an Array's or Object's number of children
};

class Document {
public:
    std::vector<Node> nodes;  // node 0 is the root once `parse` succeeds

    /// Parses `n` bytes of host UTF-8. Returns false with `error` set ("message at position N") on failure.
    bool parse(const char* text, size_t n, std::string& error) {
        nodes.clear();
        Builder sink{*this};
        if (!JsonLex::parseBytes(reinterpret_cast<const uint8_t*>(text), n, JsonLex::Utf8::Yes, sink, error)) {
            nodes.clear();
            return false;
        }
        return true;
    }

    // Builds the document from events, as the lexer reports them; a caller may drive one too, on an empty
    // document. Each open container: its node and its last child so far. An object's children are member nodes
    // (type Null, `text` the key) whose one child (`first`) is the value.
    struct Builder {
        Document& d;
        struct Open {
            uint32_t node;
            uint32_t last;
        };
        std::vector<Open> open;
        std::string key;
        bool haveKey = false;

        uint32_t add(Node n) {
            const uint32_t idx = static_cast<uint32_t>(d.nodes.size());
            d.nodes.push_back(std::move(n));
            if (open.empty()) return idx;
            Open& o = open.back();
            Node& parent = d.nodes[o.node];
            uint32_t attach = idx;
            if (parent.type == Type::Object) {
                // the member node, holding the key, then the value as its child
                Node m;
                m.text = std::move(key);
                m.first = idx;
                attach = static_cast<uint32_t>(d.nodes.size());
                d.nodes.push_back(std::move(m));
            }
            Node& p = d.nodes[o.node];
            if (o.last == kNone) p.first = attach;
            else d.nodes[o.last].next = attach;
            o.last = attach;
            p.count++;
            return idx;
        }
        bool onNull() { add(Node{}); return true; }
        bool onBool(bool b) {
            Node n;
            n.type = Type::Bool;
            n.boolean = b;
            add(std::move(n));
            return true;
        }
        bool onInt(int64_t v) {
            Node n;
            n.type = Type::Int;
            n.integer = v;
            add(std::move(n));
            return true;
        }
        bool onFloat(double v) {
            Node n;
            n.type = Type::Float;
            n.number = v;
            add(std::move(n));
            return true;
        }
        bool onString(const JsonLex::Str& s) {
            Node n;
            n.type = Type::String;
            n.text = toUtf8(s);
            add(std::move(n));
            return true;
        }
        bool onKey(const JsonLex::Str& s) {
            key = toUtf8(s);
            return true;
        }
        // A string or key given as UTF-8 (WTF-8 for a lone surrogate) rather than by the lexer.
        bool onStringUtf8(std::string text) {
            Node n;
            n.type = Type::String;
            n.text = std::move(text);
            add(std::move(n));
            return true;
        }
        bool onKeyUtf8(std::string text) {
            key = std::move(text);
            return true;
        }
        bool beginArray() {
            Node n;
            n.type = Type::Array;
            open.push_back(Open{add(std::move(n)), kNone});
            return true;
        }
        bool endArray() { open.pop_back(); return true; }
        bool beginObject() {
            Node n;
            n.type = Type::Object;
            open.push_back(Open{add(std::move(n)), kNone});
            return true;
        }
        bool endObject() { open.pop_back(); return true; }
    };

    const Node& root() const { return nodes[0]; }
    const Node& at(uint32_t i) const { return nodes[i]; }

    /// Returns the index of the value of the last member of the object `obj` named `name`, or `kNone`.
    uint32_t member(const Node& obj, const std::string& name) const {
        uint32_t found = kNone;
        for (uint32_t c = obj.first; c != kNone; c = nodes[c].next)
            if (nodes[c].text == name) found = nodes[c].first;
        return found;
    }

    /// Calls `f(key, valueIndex)` for each member of the object `obj`, in text order.
    template <class F>
    void forEachMember(const Node& obj, F&& f) const {
        for (uint32_t c = obj.first; c != kNone; c = nodes[c].next) f(nodes[c].text, nodes[c].first);
    }

    /// Returns the index of element `i` of the array `arr`, or `kNone`.
    uint32_t element(const Node& arr, uint32_t i) const {
        uint32_t c = arr.first;
        while (c != kNone && i > 0) {
            c = nodes[c].next;
            --i;
        }
        return c;
    }

    /// The text of node `i`, as `JSON.stringify(value, null, indent)` writes it, cut off after about `limit`
    /// bytes. Members are written in text order.
    std::string print(uint32_t i, int indent, size_t limit = SIZE_MAX) const {
        std::string out;
        struct Frame {
            uint32_t child;
            bool obj;
            bool firstDone;
        };
        std::vector<Frame> stack;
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
                    // the shortest form that reads back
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
                    // A member node holds its key; its value is its only child.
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
                    // a lone surrogate's WTF-8 bytes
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
