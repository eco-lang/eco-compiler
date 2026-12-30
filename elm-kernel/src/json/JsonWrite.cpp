//===- JsonWrite.cpp - JSON text of a Json.Value ---------------------------===//
//
// Arrays and objects are written by two loops of the same shape. `write` reads the plain forms, those that are not JSON
// views, directly by index. When it meets a view it calls `writeNodeTree`, which reads the view, and everything inside
// it, through the cursors of JsonMapping.hpp. A plain array or object inside a view is written there too.
//
// Each loop writes one value, then goes to the innermost container that is still open: it closes every one that is
// complete, and takes the next child of the first that is not.
//
//===----------------------------------------------------------------------===//

#include "JsonWrite.hpp"

#include "allocator/JsonMapping.hpp"
#include "allocator/StringOps.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>

using namespace Elm;

namespace Elm::Kernel::JsonWrite {

namespace {

/// The digits of a `\u` escape, by value. They are in lower case, as `JSON.stringify` writes them.
constexpr char kHex[] = "0123456789abcdef";

/// A writer of the inside of one JSON string literal, which is given the contents in pieces.
///
/// The pieces are passed in order to `units` and `bytes`, and `finish` must be called after the last. A surrogate pair
/// may be split between two pieces: a high surrogate is held back until what follows it is known. The caller writes the
/// quotes.
struct Escaper {
    std::string& out;   ///< Where the text is appended. Must outlive the `Escaper`.
    uint32_t high = 0;  ///< The high surrogate that is held back, or 0.

    /// Appends the unit `u` as a `\u` escape of four digits.
    void escapeUnit(uint32_t u) {
        out += "\\u";
        for (int s = 12; s >= 0; s -= 4) out.push_back(kHex[(u >> s) & 0xF]);
    }

    /// Appends the UTF-8 encoding of `cp`, which must be at least 0x80, because `ascii` writes the rest.
    void codePoint(uint32_t cp) {
        if (cp < 0x800) {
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

    /// Appends the ASCII character `c`, escaped if JSON requires it.
    void ascii(uint32_t c) {
        switch (c) {
        case '"': out += "\\\""; return;
        case '\\': out += "\\\\"; return;
        case '\b': out += "\\b"; return;
        case '\f': out += "\\f"; return;
        case '\n': out += "\\n"; return;
        case '\r': out += "\\r"; return;
        case '\t': out += "\\t"; return;
        default:
            if (c < 0x20) escapeUnit(c);
            else out.push_back(static_cast<char>(c));
        }
    }

    /// Takes the next UTF-16 unit, `u`. It is appended at once, unless it is a high surrogate, which is held back. One
    /// that was held back before is appended first, or together with `u` if the two are a pair.
    void unit(uint32_t u) {
        if (high != 0) {
            if (u >= 0xDC00 && u <= 0xDFFF) {
                codePoint(0x10000 + ((high - 0xD800) << 10) + (u - 0xDC00));
                high = 0;
                return;
            }
            escapeUnit(high);
            high = 0;
        }
        if (u < 0x80) ascii(u);
        else if (u >= 0xD800 && u <= 0xDBFF) high = u;
        else if (u >= 0xDC00 && u <= 0xDFFF) escapeUnit(u);
        else codePoint(u);
    }

    /// Takes the next `n` UTF-16 units, at `p`.
    void units(const u16* p, size_t n) {
        for (size_t i = 0; i < n; ++i) unit(p[i]);
    }

    /// Takes the next `n` characters, the ASCII bytes at `p`. Runs that need no escape are copied whole.
    void bytes(const u8* p, size_t n) {
        if (high != 0) {
            escapeUnit(high);
            high = 0;
        }
        size_t run = 0;
        for (size_t i = 0; i < n; ++i) {
            const u8 c = p[i];
            if (c >= 0x20 && c != '"' && c != '\\') continue;
            out.append(reinterpret_cast<const char*>(p + run), i - run);
            ascii(c);
            run = i + 1;
        }
        out.append(reinterpret_cast<const char*>(p + run), n - run);
    }

    /// Appends a high surrogate that is still held back, as an escape.
    void finish() {
        if (high != 0) escapeUnit(high);
        high = 0;
    }
};

/// Appends `v` to `out` in decimal.
void writeInt(i64 v, std::string& out) {
    char buf[24];
    auto [end, ec] = std::to_chars(buf, buf + sizeof(buf), v);
    (void)ec;
    out.append(buf, end);
}

/// Appends `d` to `out` as a JSON number, or `null` if it is an infinity or NaN, which JSON cannot write.
void writeFloat(f64 d, std::string& out) {
    if (!std::isfinite(d)) {
        out += "null";
        return;
    }
    char buf[32];
    out.append(buf, StringOps::formatFloatShortest(d, buf));
}

/// An array or object in plain form that `write` has opened and not yet closed.
///
/// The pointers are to array forms (JsonValue.hpp) in the Elm heap and are not rooted, so they are stale after the next
/// GC point.
struct Frame {
    const Custom* keys;    ///< The keys of an object, or null for an array.
    const Custom* values;  ///< The elements of an array or the values of an object. Not null.
    u32 i, n;              ///< The position of the next child, and the number of children, which is not 0.
};

/// Appends `s` to `out` as a JSON string literal, escaped as `writeString` does.
void writeStr(const json::Str& s, std::string& out);

/// Appends the JSON text of the node `root`, and of everything in it, to `out`.
///
/// `indent` is as for `write`, but must already be in the range 0 to 10. `depth0` is the number of arrays and objects
/// already open around the node in the text, and counts only for the indentation.
void writeNodeTree(const json::Node& root, int indent, size_t depth0, std::string& out) {
    /// An array or object that has been opened and not yet closed, with its next child read ahead. Reading ahead shows
    /// whether there is a first child, which decides between `[` and `[]`.
    struct Frame {
        /// Starts before the first child of `n`, an array or object. Reads no child yet.
        explicit Frame(const json::Node& n) : cursor(n), obj(n.kind == json::NodeKind::Object) {}
        json::Cursor cursor;
        bool obj;  ///< Whether it is an object, not an array.
        bool first = true;  ///< Whether no child has been taken yet, so that no comma is due.
        bool has = false;   ///< Whether there is a child in `next`, and for an object its key in `key`.
        json::Str key;
        json::Node next;
    };
    std::vector<std::unique_ptr<Frame>> stack;
    auto newline = [&](size_t depth) {
        out.push_back('\n');
        out.append(static_cast<size_t>(indent) * depth, ' ');
    };
    json::Node cur = root;
    for (;;) {
        switch (cur.kind) {
        case json::NodeKind::Null:
        case json::NodeKind::Other: out += "null"; break;
        case json::NodeKind::Bool: out += cur.boolean ? "true" : "false"; break;
        case json::NodeKind::Int: writeInt(cur.integer, out); break;
        case json::NodeKind::Float: writeFloat(cur.number, out); break;
        case json::NodeKind::String: writeStr(cur.str, out); break;
        case json::NodeKind::Array:
        case json::NodeKind::Object: {
            auto f = std::make_unique<Frame>(cur);
            f->has = f->cursor.next(&f->key, &f->next);
            if (!f->has) {
                out += f->obj ? "{}" : "[]";
            } else {
                out.push_back(f->obj ? '{' : '[');
                stack.push_back(std::move(f));
            }
            break;
        }
        }
        for (;;) {
            if (stack.empty()) return;
            Frame& f = *stack.back();
            if (!f.has) {
                const bool obj = f.obj;
                stack.pop_back();
                if (indent > 0) newline(depth0 + stack.size());
                out.push_back(obj ? '}' : ']');
                continue;
            }
            if (!f.first) out.push_back(',');
            f.first = false;
            if (indent > 0) newline(depth0 + stack.size());
            if (f.obj) {
                writeStr(f.key, out);
                out += indent > 0 ? ": " : ":";
            }
            cur = f.next;
            f.has = f.cursor.next(&f.key, &f.next);
            break;
        }
    }
}

}  // namespace

void writeString(uint64_t bits, std::string& out) {
    out.push_back('"');
    void* p = json::stringObj(bits);
    if (p) {
        Escaper e{out};
        StringOps::forEachSegmentEx(
            p, [&](const u16* u, size_t n) { e.units(u, n); }, [&](const u8* b, size_t n) { e.bytes(b, n); });
        e.finish();
    }
    out.push_back('"');
}

namespace {

void writeStr(const json::Str& s, std::string& out) {
    if (s.form == json::Str::Form::Word) {
        writeString(s.word, out);
        return;
    }
    std::u16string units;
    json::appendUnits(s, units);
    writeUnits(reinterpret_cast<const uint16_t*>(units.data()), units.size(), out);
}

}  // namespace

void writeUnits(const uint16_t* u, size_t n, std::string& out) {
    out.push_back('"');
    Escaper e{out};
    e.units(u, n);
    e.finish();
    out.push_back('"');
}

void write(uint64_t bits, int indent, std::string& out) {
    indent = std::clamp(indent, 0, 10);
    std::vector<Frame> stack;
    auto newline = [&](size_t depth) {
        out.push_back('\n');
        out.append(static_cast<size_t>(indent) * depth, ' ');
    };
    uint64_t cur = bits;
    for (;;) {
        const Custom* c = nullptr;
        switch (json::classify(cur, &c)) {
        case json::Kind::Null: out += "null"; break;
        case json::Kind::Bool: out += alloc::boolValue(hpFromBits(cur)) ? "true" : "false"; break;
        case json::Kind::Int: writeInt(json::intOf(cur), out); break;
        case json::Kind::Float: writeFloat(json::floatOf(cur), out); break;
        case json::Kind::String: writeString(cur, out); break;
        case json::Kind::Array: {
            const u32 n = json::arrayLength(c);
            if (n == 0) {
                out += "[]";
            } else {
                out.push_back('[');
                stack.push_back(Frame{nullptr, c, 0, n});
            }
            break;
        }
        case json::Kind::Object: {
            const u32 n = json::objectSize(c);
            if (n == 0) {
                out += "{}";
            } else {
                out.push_back('{');
                stack.push_back(Frame{json::objectKeys(c), json::objectValues(c), 0, n});
            }
            break;
        }
        case json::Kind::View:
            writeNodeTree(json::nodeOfWord(cur), indent, stack.size(), out);
            break;
        case json::Kind::Builder:
        case json::Kind::Other:
            out += "null";
            break;
        }
        for (;;) {
            if (stack.empty()) return;
            Frame& f = stack.back();
            if (f.i == f.n) {
                const bool obj = f.keys != nullptr;
                stack.pop_back();
                if (indent > 0) newline(stack.size());
                out.push_back(obj ? '}' : ']');
                continue;
            }
            if (f.i > 0) out.push_back(',');
            if (indent > 0) newline(stack.size());
            if (f.keys) {
                writeString(json::arrayAt(f.keys, f.i), out);
                out += indent > 0 ? ": " : ":";
            }
            cur = json::arrayAt(f.values, f.i);
            ++f.i;
            break;
        }
    }
}

}  // namespace Elm::Kernel::JsonWrite
