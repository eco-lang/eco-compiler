// Test hosts write a program's flags as JSON text, and the port echo of the end-to-end tests may have to turn a value
// of one port's type into a value of another's. The embedding API (`eco/eco_embed.h`) takes no JSON: a host builds a
// value part by part, by its type. This header converts between the two: `ecojson::fromJson` builds an owned value of a
// given type from JSON text, and `ecojson::toJson` prints a value as compact JSON. It uses no part of the runtime but
// that C API, so a host that cannot link the runtime's internals can use it too.
//
// JSON says less than an Elm type does, so the expected type decides how a piece of JSON is read. What each type
// accepts, with, for most, the words that follow "Expecting" when something else is given:
//
//   Int           an integer, or a number with an integral value, in the 64-bit range ("an INT")
//   Float         any number ("a FLOAT")
//   Bool, String  a boolean, a string ("a BOOL", "a STRING")
//   ()            null ("null"); as the whole of the flags, any JSON
//   Maybe         null is `Nothing`, and anything else is the payload of a `Just`
//   List, Array   an array ("a LIST", "an ARRAY")
//   tuple         an array with at least as many elements, the rest being ignored ("an ARRAY", "a LONGER array. ...")
//   record        an object with every field, others being ignored ("an OBJECT with a field named `f`"); a record type
//                 without fields accepts any JSON
//   Json.Value    any JSON
//   Char          a string of one UTF-16 code unit, or of two if the first is a high surrogate, the second being
//                 unchecked ("a CHAR (a string of one character)")
//   custom type   {"$": "Ctor", "a": [arguments]}, where "a" may be left out if there are no arguments
//   Dict, Set     an array of [key, value] arrays, an array of elements ("an ARRAY ...")
//   Dynamic       {"type": "<type as eco_type_print gives it>", "value": <value>}
//   Bytes         nothing: JSON cannot carry Bytes
//
// The ports of a program compiled to JavaScript cannot carry a Char, a custom type other than Maybe, a Dict, a Set or a
// Dynamic. The forms for those are for native programs only.
//
// Printing uses the same forms, so most values survive the way there and back. Among those that do not: `Just Nothing`
// prints as null, which is read as `Nothing`; a Float that is infinite or NaN prints as null; Bytes print as null; and
// a custom type with one constructor of one argument, which the program may store as the argument alone, prints with
// its constructor, which the builder then refuses. The names of fields, constructors and types are printed one byte at
// a time, and those of fields are looked up so, which is right only for ASCII names.
//
// The parser is for text that tests write, and is more lenient than JSON. A number is any run of the characters that
// numbers are made of, among which a NUL byte counts, a control character may stand unescaped in a string, and UTF-8 is
// not checked. Parsing, building and printing recurse once or more for each level of nesting, with no limit.

#ifndef ECO_TEST_SUPPORT_ECO_JSON_DRIVER_HPP
#define ECO_TEST_SUPPORT_ECO_JSON_DRIVER_HPP

#include <eco/eco_embed.h>

#ifndef ECOJSON_CALL
/// Names the C API function `f` for a call. The code below makes each of its C API calls through it.
///
/// A host that reaches the API through a table of pointers, because it loads the program with `dlopen`, can define it
/// before including this header. The functions here are inline, so every source file of one program that includes this
/// header must define it alike.
#define ECOJSON_CALL(f) f
#endif

#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace ecojson {

// ---- A small JSON DOM ----

/// A parsed JSON value, with the values inside it, which it owns.
///
/// `kind` says which of the other members holds the value: `b` for `Bool`, `i` for `Int`, `f` for `Float`, `s` for
/// `Str`, `arr` for `Arr` and `obj` for `Obj`. Nothing enforces that.
struct Node {
    /// Which JSON form a value has. A number is an `Int` if its text has no point or exponent and begins with an
    /// integer, without a plus sign, that fits in 64 bits. Otherwise it is a `Float`.
    enum Kind { Null, Bool, Int, Float, Str, Arr, Obj } kind = Null;
    bool b = false;
    int64_t i = 0;
    double f = 0;
    std::u16string s;   ///< In UTF-16, so that an unpaired surrogate survives.
    std::vector<std::unique_ptr<Node>> arr;
    /// The members in the order written, repeated keys included.
    std::vector<std::pair<std::u16string, std::unique_ptr<Node>>> obj;
};

/// A parser of one JSON text, to be used for one call of `parse`.
///
/// It refers to the text it was made from, which must outlive it. It accepts more than JSON, as the file comment
/// describes.
class Parser {
public:
    /// Creates a parser of `t`, whose characters are not copied.
    Parser(std::string_view t) : p_(t.data()), end_(t.data() + t.size()) {}
    /// Returns the value that the text holds, or null if the text cannot be read as one value with nothing but white
    /// space around it. On failure `*err` is set to the reason, unless `err` is null. On success it is left as it was.
    std::unique_ptr<Node> parse(std::string* err) {
        auto v = value();
        ws();
        if (v && p_ != end_) {
            err_ = "Unexpected token after the end of the value";
            v = nullptr;
        }
        if (!v && err) *err = err_.empty() ? "Unexpected end of JSON input" : err_;
        return v;
    }

private:
    /// Skips white space.
    void ws() {
        while (p_ < end_ && (*p_ == ' ' || *p_ == '\n' || *p_ == '\r' || *p_ == '\t')) ++p_;
    }
    /// Skips the word `w` and returns true if the text goes on with it. Otherwise skips nothing and returns false.
    bool lit(const char* w) {
        const size_t n = std::strlen(w);
        if (static_cast<size_t>(end_ - p_) < n || std::strncmp(p_, w, n) != 0) return false;
        p_ += n;
        return true;
    }
    /// Reads four hexadecimal digits into `out` and returns true. If there are not four, returns false and skips
    /// nothing.
    bool hex4(uint32_t& out) {
        if (end_ - p_ < 4) return false;
        auto r = std::from_chars(p_, p_ + 4, out, 16);
        if (r.ptr != p_ + 4) return false;
        p_ += 4;
        return true;
    }
    /// Reads the string literal that begins here, at its opening quote, and appends its text to `out`. Returns false if
    /// the literal does not end or has a bad escape.
    ///
    /// An escaped surrogate is taken as it is, paired or not. UTF-8 is decoded without checks: the bytes after a lead
    /// byte are taken as continuation bytes whatever they are, a closing quote included.
    bool str(std::u16string& out) {
        ++p_;
        while (p_ < end_ && *p_ != '"') {
            unsigned char c = static_cast<unsigned char>(*p_);
            if (c == '\\') {
                ++p_;
                if (p_ >= end_) return false;
                char e = *p_++;
                switch (e) {
                    case '"': out += u'"'; break;
                    case '\\': out += u'\\'; break;
                    case '/': out += u'/'; break;
                    case 'b': out += u'\b'; break;
                    case 'f': out += u'\f'; break;
                    case 'n': out += u'\n'; break;
                    case 'r': out += u'\r'; break;
                    case 't': out += u'\t'; break;
                    case 'u': {
                        uint32_t u;
                        if (!hex4(u)) return false;
                        out += static_cast<char16_t>(u);
                        break;
                    }
                    default: return false;
                }
                continue;
            }
            // The lead byte of a UTF-8 sequence says how many bytes follow it.
            uint32_t cp = c;
            int extra = 0;
            if (c >= 0xF0) {
                cp = c & 0x07;
                extra = 3;
            } else if (c >= 0xE0) {
                cp = c & 0x0F;
                extra = 2;
            } else if (c >= 0xC0) {
                cp = c & 0x1F;
                extra = 1;
            }
            ++p_;
            for (int k = 0; k < extra && p_ < end_; ++k) cp = (cp << 6) | (static_cast<unsigned char>(*p_++) & 0x3F);
            if (cp >= 0x10000) {
                out += static_cast<char16_t>(0xD800 + ((cp - 0x10000) >> 10));
                out += static_cast<char16_t>(0xDC00 + ((cp - 0x10000) & 0x3FF));
            } else {
                out += static_cast<char16_t>(cp);
            }
        }
        if (p_ >= end_) return false;
        ++p_;
        return true;
    }
    /// Reads the next value, after any white space, or returns null.
    ///
    /// The reason for a null is in `err_`, which is empty if the text ended where a value was expected. Of a run of
    /// number characters that is not a number, the longest beginning that is one counts, or 0 if there is none: `1-2`
    /// is 1.
    std::unique_ptr<Node> value() {
        ws();
        if (p_ >= end_) return nullptr;
        auto n = std::make_unique<Node>();
        if (*p_ == '{') {
            n->kind = Node::Obj;
            ++p_;
            ws();
            if (p_ < end_ && *p_ == '}') {
                ++p_;
                return n;
            }
            for (;;) {
                ws();
                if (p_ >= end_ || *p_ != '"') return err("Expected a property name"), nullptr;
                std::u16string k;
                if (!str(k)) return err("Bad string"), nullptr;
                ws();
                if (p_ >= end_ || *p_++ != ':') return err("Expected ':'"), nullptr;
                auto v = value();
                if (!v) return nullptr;
                n->obj.emplace_back(std::move(k), std::move(v));
                ws();
                if (p_ < end_ && *p_ == ',') {
                    ++p_;
                    continue;
                }
                if (p_ < end_ && *p_ == '}') {
                    ++p_;
                    return n;
                }
                return err("Expected ',' or '}'"), nullptr;
            }
        }
        if (*p_ == '[') {
            n->kind = Node::Arr;
            ++p_;
            ws();
            if (p_ < end_ && *p_ == ']') {
                ++p_;
                return n;
            }
            for (;;) {
                auto v = value();
                if (!v) return nullptr;
                n->arr.push_back(std::move(v));
                ws();
                if (p_ < end_ && *p_ == ',') {
                    ++p_;
                    continue;
                }
                if (p_ < end_ && *p_ == ']') {
                    ++p_;
                    return n;
                }
                return err("Expected ',' or ']'"), nullptr;
            }
        }
        if (*p_ == '"') {
            n->kind = Node::Str;
            if (!str(n->s)) return err("Bad string"), nullptr;
            return n;
        }
        if (lit("true")) {
            n->kind = Node::Bool;
            n->b = true;
            return n;
        }
        if (lit("false")) {
            n->kind = Node::Bool;
            return n;
        }
        if (lit("null")) return n;
        const char* s = p_;
        bool isFloat = false;
        while (p_ < end_ && std::strchr("+-0123456789.eE", *p_)) {
            if (*p_ == '.' || *p_ == 'e' || *p_ == 'E') isFloat = true;
            ++p_;
        }
        if (s == p_) return err(std::string("Unexpected token ") + *s), nullptr;
        if (!isFloat) {
            n->kind = Node::Int;
            auto r = std::from_chars(s, p_, n->i);
            if (r.ec == std::errc()) return n;
        }
        n->kind = Node::Float;
        n->f = std::strtod(std::string(s, p_).c_str(), nullptr);
        return n;
    }
    /// Records `m` as the reason for the failure, unless there is one already.
    void err(std::string m) {
        if (err_.empty()) err_ = std::move(m);
    }
    /// The next character to read. Together with `end_` it points into the text given to the constructor.
    const char* p_;
    const char* end_;
    /// The first reason recorded for a failure, or empty.
    std::string err_;
};

/// Appends the UTF-8 encoding of `cp` to `out`. `cp` is not checked: a surrogate gets the three bytes its number gives.
inline void putUtf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

/// Appends `s` to `out` as a JSON string literal in UTF-8. Control characters below U+0020 and unpaired surrogates are
/// written as escapes.
inline void quote(const std::u16string& s, std::string& out) {
    out += '"';
    for (size_t i = 0; i < s.size(); ++i) {
        const uint32_t c = s[i];
        if (c == '"') {
            out += "\\\"";
        } else if (c == '\\') {
            out += "\\\\";
        } else if (c == '\n') {
            out += "\\n";
        } else if (c == '\r') {
            out += "\\r";
        } else if (c == '\t') {
            out += "\\t";
        } else if (c < 0x20) {
            char b[8];
            std::snprintf(b, sizeof b, "\\u%04x", c);
            out += b;
        } else if (c >= 0xD800 && c < 0xDC00 && i + 1 < s.size() && s[i + 1] >= 0xDC00 && s[i + 1] < 0xE000) {
            putUtf8(out, 0x10000 + ((c - 0xD800) << 10) + (s[i + 1] - 0xDC00));
            ++i;
        } else if (c >= 0xD800 && c < 0xE000) {
            char b[8];
            std::snprintf(b, sizeof b, "\\u%04x", c);
            out += b;
        } else {
            putUtf8(out, c);
        }
    }
    out += '"';
}

/// Returns `d` as a JSON number with the fewest significant digits, up to 17, that read back as `d`, or "null" if `d`
/// is infinite or NaN.
///
/// The form is that of `%g`, not JavaScript's: 100 gives `1e+02`, and negative zero gives `-0`.
inline std::string number(double d) {
    if (!std::isfinite(d)) return "null";
    char buf[40];
    std::snprintf(buf, sizeof buf, "%.17g", d);
    for (int p = 1; p <= 17; ++p) {
        char t[40];
        std::snprintf(t, sizeof t, "%.*g", p, d);
        if (std::strtod(t, nullptr) == d) {
            std::snprintf(buf, sizeof buf, "%s", t);
            break;
        }
    }
    return buf;
}

/// Appends `n` to `out` as JSON text, laid out as JavaScript's `JSON.stringify(n, null, indent)` does: with a line for
/// each element or member if `indent` is above 0, and otherwise on one line without spaces.
///
/// `depth` is the number of arrays and objects around `n`, which its lines are indented for. An `Int` is written in
/// full and a `Float` as `number` writes it, so a number's text can differ from JavaScript's.
inline void print(const Node& n, int indent, size_t depth, std::string& out) {
    // Ends the line, and indents the next one for `d` levels.
    auto nl = [&](size_t d) {
        if (indent <= 0) return;
        out += '\n';
        out.append(static_cast<size_t>(indent) * d, ' ');
    };
    switch (n.kind) {
        case Node::Null: out += "null"; break;
        case Node::Bool: out += n.b ? "true" : "false"; break;
        case Node::Int: out += std::to_string(n.i); break;
        case Node::Float: out += number(n.f); break;
        case Node::Str: quote(n.s, out); break;
        case Node::Arr:
            if (n.arr.empty()) {
                out += "[]";
                break;
            }
            out += '[';
            for (size_t k = 0; k < n.arr.size(); ++k) {
                if (k) out += ',';
                nl(depth + 1);
                print(*n.arr[k], indent, depth + 1, out);
            }
            nl(depth);
            out += ']';
            break;
        case Node::Obj:
            if (n.obj.empty()) {
                out += "{}";
                break;
            }
            out += '{';
            for (size_t k = 0; k < n.obj.size(); ++k) {
                if (k) out += ',';
                nl(depth + 1);
                quote(n.obj[k].first, out);
                out += indent > 0 ? ": " : ":";
                print(*n.obj[k].second, indent, depth + 1, out);
            }
            nl(depth);
            out += '}';
            break;
    }
}

/// Returns `s` with each byte made one UTF-16 code unit, which is its text only if it is ASCII.
inline std::u16string u16(std::string_view s) {
    std::u16string out;
    for (char c : s) out += static_cast<char16_t>(static_cast<unsigned char>(c));
    return out;
}

// ---- JSON to builder ----

/// One conversion of parsed JSON into the parts of a value, given to a builder of the C API.
///
/// It is for one call of `build`. It refers to the builder without owning it, and the builder must stay valid until
/// `build` returns.
class FromJson {
public:
    /// Creates a conversion that adds to `b`, which must not be null and must have no parts yet.
    explicit FromJson(eco_builder* b) : b_(b) {}

    /// Adds the value of type `t` that `v` describes to the builder, and returns whether it could. `t` must be the
    /// builder's type. The caller finishes the builder on success, and frees it on failure.
    ///
    /// `flagsRoot` says that `v` is the whole of a program's flags, so that any JSON is accepted if `t` is `()`.
    bool build(eco_type t, const Node& v, bool flagsRoot) { return go(t, v, flagsRoot); }
    /// Returns the reason `build` failed: the path reached in the JSON, if it is not empty, the JSON at fault, and what
    /// was expected. It is empty if `build` has not failed. The reference is valid while this object lives.
    const std::string& problem() const { return problem_; }

private:
    /// Records that `v` is not what was wanted, with the current path, and returns false. `expecting` completes the
    /// sentence "Expecting ...".
    ///
    /// The message shows `v` as indented JSON, cut after 500 bytes, possibly in the middle of a character.
    bool fail(const Node& v, const std::string& expecting) {
        std::string shown;
        print(v, 4, 0, shown);
        if (shown.size() > 500) shown = shown.substr(0, 500) + "...";
        std::string indented = "    ";
        for (char ch : shown) {
            indented += ch;
            if (ch == '\n') indented += "    ";
        }
        std::string where = "json";
        for (const auto& step : path_) where += step;
        problem_ = (path_.empty() ? std::string("Problem with the given value:")
                                  : "Problem with the value at " + where + ":") +
                   "\n\n" + indented + "\n\nExpecting " + expecting;
        return false;
    }
    /// Returns whether `rc`, the result of a call on the builder, is success. If it is not, records the builder's own
    /// reason as the failure, with `v` as the JSON at fault.
    bool ok(int rc, const Node& v) {
        if (rc == 0) return true;
        return fail(v, std::string("a value the program can take: ") + ECOJSON_CALL(eco_builder_error)(b_));
    }
    /// Returns whether `v` is a number with an integral value in the range of `int64_t`, and if so sets `*out` to it.
    /// Negative zero counts as 0.
    static bool isInt(const Node& v, int64_t* out) {
        if (v.kind == Node::Int) {
            *out = v.i;
            return true;
        }
        if (v.kind != Node::Float) return false;
        if (v.f == 0.0) {
            *out = 0;
            return true;
        }
        if (std::trunc(v.f) != v.f || v.f < -9223372036854775808.0 || v.f >= 9223372036854775808.0) return false;
        *out = static_cast<int64_t>(v.f);
        return true;
    }
    /// Returns the value of the first member of `v` with the key `name`, or null if there is none, as when `v` is not
    /// an object. The pointer is valid while `v` is. A key given twice has its last value in JavaScript, and its first
    /// here.
    const Node* member(const Node& v, const char* name) {
        const std::u16string k = u16(name);
        for (const auto& [key, val] : v.obj)
            if (key == k) return val.get();
        return nullptr;
    }

    /// Adds `v` to the builder where a `Json.Value`, or a part of one, is expected, and returns whether it could. Every
    /// member of an object is passed on, and the builder deals with repeated keys.
    bool json(const Node& v) {
        switch (v.kind) {
            case Node::Null: return ok(ECOJSON_CALL(eco_json_null)(b_), v);
            case Node::Bool: return ok(ECOJSON_CALL(eco_json_bool)(b_, v.b), v);
            case Node::Int: return ok(ECOJSON_CALL(eco_json_int)(b_, v.i), v);
            case Node::Float: return ok(ECOJSON_CALL(eco_json_float)(b_, v.f), v);
            case Node::Str:
                return ok(ECOJSON_CALL(eco_json_string_utf16)(b_, reinterpret_cast<const uint16_t*>(v.s.data()), v.s.size()), v);
            case Node::Arr:
                if (!ok(ECOJSON_CALL(eco_json_begin_array)(b_), v)) return false;
                for (const auto& e : v.arr)
                    if (!json(*e)) return false;
                return ok(ECOJSON_CALL(eco_end)(b_), v);
            case Node::Obj:
                if (!ok(ECOJSON_CALL(eco_json_begin_object)(b_), v)) return false;
                for (const auto& [k, e] : v.obj) {
                    if (!ok(ECOJSON_CALL(eco_json_key_utf16)(b_, reinterpret_cast<const uint16_t*>(k.data()), k.size()), v)) return false;
                    if (!json(*e)) return false;
                }
                return ok(ECOJSON_CALL(eco_end)(b_), v);
        }
        return false;
    }

    /// Adds the value of type `t` that `v` describes to the builder, as the file comment sets out for each type, and
    /// returns whether it could.
    ///
    /// `flagsRoot` is as for `build`, and is not passed on to the parts of `v`. A step added to `path_` is taken off
    /// again only on success, so after a failure `path_` still holds the steps added on the way to it. A Dict entry
    /// that is not a [key, value] array fails before its step is added, so `path_` then leads only to the Dict.
    bool go(eco_type t, const Node& v, bool flagsRoot = false) {
        switch (ECOJSON_CALL(eco_type_kind)(t)) {
            case ECO_INT: {
                int64_t i;
                if (!isInt(v, &i)) return fail(v, "an INT");
                return ok(ECOJSON_CALL(eco_put_int)(b_, i), v);
            }
            case ECO_FLOAT:
                if (v.kind == Node::Int) return ok(ECOJSON_CALL(eco_put_float)(b_, static_cast<double>(v.i)), v);
                if (v.kind == Node::Float) return ok(ECOJSON_CALL(eco_put_float)(b_, v.f), v);
                return fail(v, "a FLOAT");
            case ECO_BOOL:
                if (v.kind != Node::Bool) return fail(v, "a BOOL");
                return ok(ECOJSON_CALL(eco_put_bool)(b_, v.b), v);
            case ECO_STRING:
                if (v.kind != Node::Str) return fail(v, "a STRING");
                return ok(ECOJSON_CALL(eco_put_string_utf16)(b_, reinterpret_cast<const uint16_t*>(v.s.data()), v.s.size()), v);
            case ECO_UNIT:
                if (!flagsRoot && v.kind != Node::Null) return fail(v, "null");
                return ok(ECOJSON_CALL(eco_put_unit)(b_), v);
            case ECO_CHAR: {
                if (v.kind == Node::Str && (v.s.size() == 1 || (v.s.size() == 2 && v.s[0] >= 0xD800 && v.s[0] < 0xDC00))) {
                    const uint32_t cp = v.s.size() == 1 ? v.s[0] : 0x10000 + ((v.s[0] - 0xD800u) << 10) + (v.s[1] - 0xDC00u);
                    return ok(ECOJSON_CALL(eco_put_char)(b_, cp), v);
                }
                return fail(v, "a CHAR (a string of one character)");
            }
            case ECO_MAYBE: {
                if (v.kind == Node::Null) return ok(ECOJSON_CALL(eco_put_nothing)(b_), v);
                if (!ok(ECOJSON_CALL(eco_begin_just)(b_), v)) return false;
                if (!go(ECOJSON_CALL(eco_type_ctor_arg)(t, ECOJSON_CALL(eco_type_ctor_index)(t, "Just"), 0), v)) return false;
                return ok(ECOJSON_CALL(eco_end)(b_), v);
            }
            case ECO_LIST:
            case ECO_ARRAY:
            case ECO_SET: {
                const int k = ECOJSON_CALL(eco_type_kind)(t);
                if (v.kind != Node::Arr) return fail(v, k == ECO_LIST ? "a LIST" : "an ARRAY");
                eco_type elem;
                if (k == ECO_SET) {
                    elem = ECOJSON_CALL(eco_type_arg)(t, 0);
                } else {
                    elem = ECOJSON_CALL(eco_type_arg)(t, 0);
                }
                if (!ok(k == ECO_LIST ? ECOJSON_CALL(eco_begin_list)(b_) : k == ECO_ARRAY ? ECOJSON_CALL(eco_begin_array)(b_) : ECOJSON_CALL(eco_begin_set)(b_), v))
                    return false;
                for (size_t i = 0; i < v.arr.size(); ++i) {
                    path_.push_back("[" + std::to_string(i) + "]");
                    if (!go(elem, *v.arr[i])) return false;
                    path_.pop_back();
                }
                return ok(ECOJSON_CALL(eco_end)(b_), v);
            }
            case ECO_TUPLE: {
                const uint32_t arity = ECOJSON_CALL(eco_type_arg_count)(t);
                if (v.kind != Node::Arr) return fail(v, "an ARRAY");
                if (!ok(ECOJSON_CALL(eco_begin_tuple)(b_), v)) return false;
                for (uint32_t i = 0; i < arity; ++i) {
                    if (i >= v.arr.size())
                        return fail(v, "a LONGER array. Need index " + std::to_string(i) + " but only see " +
                                           std::to_string(v.arr.size()) + " entries");
                    path_.push_back("[" + std::to_string(i) + "]");
                    if (!go(ECOJSON_CALL(eco_type_arg)(t, i), *v.arr[i])) return false;
                    path_.pop_back();
                }
                return ok(ECOJSON_CALL(eco_end)(b_), v);
            }
            case ECO_RECORD: {
                const uint32_t n = ECOJSON_CALL(eco_type_field_count)(t);
                if (n == 0 && v.kind == Node::Obj) return ok(ECOJSON_CALL(eco_begin_record)(b_), v) && ok(ECOJSON_CALL(eco_end)(b_), v);
                for (uint32_t i = 0; i < n; ++i) {
                    const char* name = ECOJSON_CALL(eco_type_field_name)(t, i);
                    if (v.kind != Node::Obj || !member(v, name))
                        return fail(v, std::string("an OBJECT with a field named `") + name + "`");
                }
                if (!ok(ECOJSON_CALL(eco_begin_record)(b_), v)) return false;
                for (uint32_t i = 0; i < n; ++i) {
                    const char* name = ECOJSON_CALL(eco_type_field_name)(t, i);
                    if (!ok(ECOJSON_CALL(eco_field)(b_, name), v)) return false;
                    path_.push_back(std::string(".") + name);
                    if (!go(ECOJSON_CALL(eco_type_field)(t, i), *member(v, name))) return false;
                    path_.pop_back();
                }
                return ok(ECOJSON_CALL(eco_end)(b_), v);
            }
            case ECO_JSON: return json(v);
            case ECO_CUSTOM: {
                const Node* tag = v.kind == Node::Obj ? member(v, "$") : nullptr;
                if (!tag || tag->kind != Node::Str) return fail(v, "an OBJECT with a field named `$`");
                std::string name;
                for (char16_t c : tag->s) putUtf8(name, c);
                const uint32_t c = ECOJSON_CALL(eco_type_ctor_index)(t, name.c_str());
                if (c == 0xFFFFFFFFu) {
                    const char* tn = ECOJSON_CALL(eco_type_name)(t);
                    return fail(v, std::string("a constructor of ") + (tn ? tn : "the type"));
                }
                const uint32_t arity = ECOJSON_CALL(eco_type_ctor_arity)(t, c);
                if (arity == 0) return ok(ECOJSON_CALL(eco_put_ctor)(b_, name.c_str()), v);
                const Node* args = member(v, "a");
                if (!args || args->kind != Node::Arr || args->arr.size() < arity)
                    return fail(v, "an OBJECT with a field named `a`, an ARRAY of " + std::to_string(arity) +
                                       " arguments");
                if (!ok(ECOJSON_CALL(eco_begin_ctor)(b_, name.c_str()), v)) return false;
                for (uint32_t i = 0; i < arity; ++i) {
                    path_.push_back(".a[" + std::to_string(i) + "]");
                    if (!go(ECOJSON_CALL(eco_type_ctor_arg)(t, c, i), *args->arr[i])) return false;
                    path_.pop_back();
                }
                return ok(ECOJSON_CALL(eco_end)(b_), v);
            }
            case ECO_DICT: {
                if (v.kind != Node::Arr) return fail(v, "an ARRAY of [key, value] pairs");
                eco_type kt = ECOJSON_CALL(eco_type_arg)(t, 0), vt = ECOJSON_CALL(eco_type_arg)(t, 1);
                if (!ok(ECOJSON_CALL(eco_begin_dict)(b_), v)) return false;
                for (size_t i = 0; i < v.arr.size(); ++i) {
                    const Node& pr = *v.arr[i];
                    if (pr.kind != Node::Arr || pr.arr.size() < 2) return fail(pr, "an ARRAY of [key, value]");
                    path_.push_back("[" + std::to_string(i) + "]");
                    if (!go(kt, *pr.arr[0]) || !go(vt, *pr.arr[1])) return false;
                    path_.pop_back();
                }
                return ok(ECOJSON_CALL(eco_end)(b_), v);
            }
            case ECO_DYNAMIC: {
                const Node* ty = v.kind == Node::Obj ? member(v, "type") : nullptr;
                const Node* val = v.kind == Node::Obj ? member(v, "value") : nullptr;
                if (!ty || ty->kind != Node::Str || !val) return fail(v, "an OBJECT with fields `type` and `value`");
                std::string tn;
                for (char16_t c : ty->s) putUtf8(tn, c);
                const eco_type inner = ECOJSON_CALL(eco_type_lookup)(tn.c_str());
                if (inner == ECO_TYPE_NONE) return fail(v, "a type the program has, not `" + tn + "`");
                if (!ok(ECOJSON_CALL(eco_begin_dynamic)(b_, inner), v)) return false;
                if (!go(inner, *val)) return false;
                return ok(ECOJSON_CALL(eco_end)(b_), v);
            }
            case ECO_BYTES: return fail(v, "BYTES, which JSON cannot carry");
            default: return fail(v, "a value of a type JSON cannot describe");
        }
    }

    /// The builder that the parts are added to. Not owned, and not null.
    eco_builder* b_;
    /// The steps from the whole JSON to the value being converted, such as `[0]` or `.age`. The key and the value of a
    /// Dict entry have the same path, and the payload of a Dynamic and the parts of a `Json.Value` add no step.
    std::vector<std::string> path_;
    /// What `problem` returns.
    std::string problem_;
};

/// Where a value is going, which decides the first line of a refusal, and whether any JSON is accepted for a value
/// whose whole type is `()`.
struct Context {
    /// The name of the port, or null for the program's flags. It is not copied, and is read only while `fromJson` runs.
    const char* port = nullptr;
};

/// Returns a new owned value of type `t` made from the JSON `text`, with a reference for the caller to drop with
/// `eco_value_unref`, or null if the text cannot be parsed, does not describe a value of that type, or the value cannot
/// be built.
///
/// On failure `*error` is set to a message for the user, unless `error` is null: a first line for the port or the flags
/// that `ctx` names, and then the problem. On success it is left as it was. The program's types must be known, as the C
/// API's type functions need. A type of kind `ECO_OPAQUE`, and `ECO_TYPE_NONE`, are refused whatever the text is.
inline eco_owned_value* fromJson(eco_type t, std::string_view text, std::string* error, Context ctx = {}) {
    const std::string head =
        ctx.port ? std::string("Trying to send an unexpected type of value through port `") + ctx.port + "`:\n"
                 : std::string("Problem with the flags given to your Elm program on initialization.\n\n");
    std::string perr;
    auto doc = Parser(text).parse(&perr);
    if (!doc) {
        if (error) *error = head + "This is not valid JSON! " + perr;
        return nullptr;
    }
    eco_builder* b = ECOJSON_CALL(eco_builder_new)(t);
    FromJson fj(b);
    if (!fj.build(t, *doc, ctx.port == nullptr)) {
        ECOJSON_CALL(eco_builder_free)(b);
        if (error) *error = head + fj.problem();
        return nullptr;
    }
    eco_owned_value* o = ECOJSON_CALL(eco_builder_finish)(b);
    if (!o && error) *error = head + ECOJSON_CALL(eco_last_error)();
    return o;
}

// ---- Value to JSON ----

/// Appends the value at `v` to `out` as compact JSON, in the forms the file comment sets out.
///
/// The cursor `v` must be valid throughout the call. What cannot be printed does not fail: Bytes, and a value of a kind
/// not described there, are written as null. The fields of a record come in name order. In a Dynamic, a type whose text
/// is longer than 511 bytes is cut short, and cannot then be read back.
inline void toJson(const eco_value* v, std::string& out);

/// Appends the String or JSON string at `v` to `out` as a JSON string literal, or an empty one if it cannot be read.
inline void segmentsToJson(const eco_value* v, std::string& out) {
    std::u16string s;
    ECOJSON_CALL(eco_value_string_segments)(
        v,
        [](const void* p, size_t n, int enc, void* u) {
            auto* o = static_cast<std::u16string*>(u);
            if (enc == ECO_ENC_UTF16) {
                o->append(static_cast<const char16_t*>(p), n);
            } else if (enc == ECO_ENC_ASCII) {
                for (size_t i = 0; i < n; ++i) *o += static_cast<char16_t>(static_cast<const uint8_t*>(p)[i]);
            } else {
                const uint8_t* b = static_cast<const uint8_t*>(p);
                for (size_t i = 0; i < n;) {
                    uint32_t cp = b[i];
                    int extra = cp >= 0xF0 ? 3 : cp >= 0xE0 ? 2 : cp >= 0xC0 ? 1 : 0;
                    if (extra) cp &= (0x3F >> extra);
                    ++i;
                    for (int k = 0; k < extra && i < n; ++k) cp = (cp << 6) | (b[i++] & 0x3F);
                    if (cp >= 0x10000) {
                        *o += static_cast<char16_t>(0xD800 + ((cp - 0x10000) >> 10));
                        *o += static_cast<char16_t>(0xDC00 + ((cp - 0x10000) & 0x3FF));
                    } else {
                        *o += static_cast<char16_t>(cp);
                    }
                }
            }
            return 0;
        },
        &s);
    quote(s, out);
}

/// Appends the elements of the List, Array, Set, Dict or JSON array at `v` to `out` as a JSON array.
///
/// `pairs` must be true for a Dict, whose entries are written as [key, value] arrays, and false for the others. A walk
/// that fails, or cannot start, ends the array there without an error.
inline void iterJson(const eco_value* v, std::string& out, bool pairs) {
    eco_iter* it = ECOJSON_CALL(eco_iter_new)(v);
    eco_value e, val;
    bool first = true;
    out += '[';
    while (ECOJSON_CALL(eco_iter_next)(it, &e, pairs ? &val : nullptr) == 1) {
        if (!first) out += ',';
        first = false;
        if (pairs) {
            out += '[';
            toJson(&e, out);
            out += ',';
            toJson(&val, out);
            out += ']';
        } else {
            toJson(&e, out);
        }
    }
    ECOJSON_CALL(eco_iter_free)(it);
    out += ']';
}

/// Appends the `Json.Value` at `v`, or the part of one, to `out` as compact JSON, or null if it cannot be read.
inline void jsonToJson(const eco_value* v, std::string& out) {
    switch (ECOJSON_CALL(eco_value_json_kind)(v)) {
        case ECO_JSON_NULL: out += "null"; return;
        case ECO_JSON_BOOL: out += ECOJSON_CALL(eco_value_bool)(v) ? "true" : "false"; return;
        case ECO_JSON_INT: out += std::to_string(ECOJSON_CALL(eco_value_int)(v)); return;
        case ECO_JSON_FLOAT: out += number(ECOJSON_CALL(eco_value_float)(v)); return;
        case ECO_JSON_STRING: segmentsToJson(v, out); return;
        case ECO_JSON_ARRAY: iterJson(v, out, false); return;
        case ECO_JSON_OBJECT: {
            eco_iter* it = ECOJSON_CALL(eco_iter_new)(v);
            eco_value k, val;
            bool first = true;
            out += '{';
            while (ECOJSON_CALL(eco_iter_next)(it, &k, &val) == 1) {
                if (!first) out += ',';
                first = false;
                segmentsToJson(&k, out);
                out += ':';
                jsonToJson(&val, out);
            }
            ECOJSON_CALL(eco_iter_free)(it);
            out += '}';
            return;
        }
        default: out += "null"; return;
    }
}

inline void toJson(const eco_value* v, std::string& out) {
    eco_value c;
    switch (ECOJSON_CALL(eco_value_kind)(v)) {
        case ECO_INT: out += std::to_string(ECOJSON_CALL(eco_value_int)(v)); return;
        case ECO_FLOAT: out += number(ECOJSON_CALL(eco_value_float)(v)); return;
        case ECO_CHAR: {
            std::u16string s;
            const uint32_t cp = ECOJSON_CALL(eco_value_char)(v);
            if (cp >= 0x10000) {
                s += static_cast<char16_t>(0xD800 + ((cp - 0x10000) >> 10));
                s += static_cast<char16_t>(0xDC00 + ((cp - 0x10000) & 0x3FF));
            } else {
                s += static_cast<char16_t>(cp);
            }
            quote(s, out);
            return;
        }
        case ECO_BOOL: out += ECOJSON_CALL(eco_value_bool)(v) ? "true" : "false"; return;
        case ECO_UNIT: out += "null"; return;
        case ECO_STRING: segmentsToJson(v, out); return;
        case ECO_MAYBE:
            if (ECOJSON_CALL(eco_value_just)(v, &c) == ECO_VALUE_OK) {
                toJson(&c, out);
            } else {
                out += "null";
            }
            return;
        case ECO_LIST:
        case ECO_ARRAY:
        case ECO_SET: iterJson(v, out, false); return;
        case ECO_DICT: iterJson(v, out, true); return;
        case ECO_TUPLE: {
            out += '[';
            const uint32_t n = ECOJSON_CALL(eco_value_count)(v);
            for (uint32_t i = 0; i < n; ++i) {
                if (i) out += ',';
                ECOJSON_CALL(eco_value_at)(v, i, &c);
                toJson(&c, out);
            }
            out += ']';
            return;
        }
        case ECO_RECORD: {
            const eco_type t = ECOJSON_CALL(eco_value_type)(v);
            out += '{';
            const uint32_t n = ECOJSON_CALL(eco_value_count)(v);
            for (uint32_t i = 0; i < n; ++i) {
                if (i) out += ',';
                quote(u16(ECOJSON_CALL(eco_type_field_name)(t, i)), out);
                out += ':';
                ECOJSON_CALL(eco_value_at)(v, i, &c);
                toJson(&c, out);
            }
            out += '}';
            return;
        }
        case ECO_CUSTOM: {
            out += "{\"$\":";
            quote(u16(ECOJSON_CALL(eco_value_ctor_name)(v)), out);
            const uint32_t n = ECOJSON_CALL(eco_value_count)(v);
            if (n) {
                out += ",\"a\":[";
                for (uint32_t i = 0; i < n; ++i) {
                    if (i) out += ',';
                    ECOJSON_CALL(eco_value_at)(v, i, &c);
                    toJson(&c, out);
                }
                out += ']';
            }
            out += '}';
            return;
        }
        case ECO_DYNAMIC: {
            ECOJSON_CALL(eco_value_dynamic)(v, &c);
            char tn[512];
            ECOJSON_CALL(eco_type_print)(ECOJSON_CALL(eco_value_type)(&c), tn, sizeof tn);
            out += "{\"type\":";
            quote(u16(tn), out);
            out += ",\"value\":";
            toJson(&c, out);
            out += '}';
            return;
        }
        case ECO_JSON: jsonToJson(v, out); return;
        default: out += "null"; return;
    }
}

/// Returns the value at `v` as compact JSON, as the overload that appends to a string writes it.
inline std::string toJson(const eco_value* v) {
    std::string out;
    toJson(v, out);
    return out;
}

}  // namespace ecojson

#endif  // ECO_TEST_SUPPORT_ECO_JSON_DRIVER_HPP
