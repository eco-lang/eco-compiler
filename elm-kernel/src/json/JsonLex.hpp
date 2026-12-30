//===- JsonLex.hpp - The JSON lexer and parser, over any sink --------------===//
//
// Different consumers of JSON want different results from it, but should agree on which texts are JSON and what each
// text means. This component is the shared part: one grammar, that of JavaScript's `JSON.parse`, with nothing built.
//
// `Parser` reads the text and reports what it finds to a sink, a type supplied by the caller with one method per
// event: a null, an integer, a double, a member's key, the start or end of an array, and so on. The sink decides what
// to build. For example, `JsonTape::Document::Builder` builds a C++ tree, and a sink in JsonExports.cpp builds
// `Json.Value`s in the Elm heap. The parser itself does not use the Elm heap. `parseBytes` and `parseUnits` are the
// entry points.
//
// The text arrives as units of one of two sizes:
//   - bytes, which are ASCII, or UTF-8 that is checked as it is read (see `Utf8`);
//   - UTF-16 units, which are not checked for unpaired surrogates.
// Error positions count these units from 0, so for the same text they can differ between the two.
//
// A string or key reaches the sink as a `Str`. From byte input it is ASCII bytes if it has no escape and no non-ASCII
// character, and UTF-16 units otherwise. From UTF-16 input it is always UTF-16 units. An unpaired surrogate written as
// `\uXXXX` is kept as that one unit, as JavaScript keeps it.
//
// `JSON.parse` gives only doubles, but here a number written without a fraction or exponent is reported as an exact
// `int64_t` if it fits one, except `-0`. All other numbers are reported as doubles, `1.0` and `1e2` included. As with
// `JSON.parse`, one too large for a double becomes an infinity, and one too small becomes 0 or a subnormal. Reading
// some doubles correctly depends on the C locale (see `Parser`).
//
// The parser keeps open arrays and objects on an explicit stack, not the call stack, and sets no limit on the nesting
// depth.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JSON_LEX_H
#define ECO_JSON_LEX_H

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace Elm {
namespace JsonLex {

/// The text of a string or key, without its quotes and with its escapes decoded, as a sink receives it.
///
/// A `Str` does not own its text. In one from `Parser`, the text is in the input or in a buffer the parser reuses. A
/// sink may use the text only during the call that receives it, so it copies what it keeps. By convention `isBytes`
/// says which pointer is set; the other is null.
struct Str {
    const uint8_t* bytes = nullptr;   ///< If `isBytes`, `len` bytes, all below 0x80.
    const uint16_t* units = nullptr;  ///< If not `isBytes`, `len` UTF-16 units, perhaps with unpaired surrogates.
    size_t len = 0;                   ///< In bytes or in units, whichever is set.
    bool isBytes = true;
};

/// Whether byte input may hold non-ASCII characters. It has no effect on UTF-16 input.
///
/// With `No`, a byte of 0x80 or above is an error. With `Yes`, such bytes are accepted inside strings and keys, where
/// they must be well-formed UTF-8. Outside them the grammar allows ASCII only.
enum class Utf8 { No, Yes };

/// One parse of one JSON text, reported to a sink.
///
/// A `Parser` refers to the text and to the sink and owns neither. Both must outlive the parse, and the text must stay
/// unchanged and at the same address. Text that a collection could move or free must therefore be copied out of the Elm
/// heap first if the sink can cause one.
///
/// The decimal point of the current C locale must be `.` during the parse, as it is in the "C" locale. With another,
/// some numbers, such as one with a decimal point and more than 15 significant digits, lose their fraction and any
/// exponent without that being reported as an error.
///
/// `Unit` is `uint8_t` or `uint16_t`. `Sink` must provide `bool onNull()`, `bool onBool(bool)`, `bool onInt(int64_t)`,
/// `bool onFloat(double)`, `bool onString(const Str&)`, `bool onKey(const Str&)`, `bool beginArray()`,
/// `bool endArray()`, `bool beginObject()` and `bool endObject()`. Each returns true to go on, or false to refuse,
/// which ends the parse with no further calls.
///
/// The calls come in text order. An array is `beginArray`, its elements, `endArray`. An object is `beginObject`, then
/// `onKey` and a value for each member, then `endObject`. A key that is repeated in an object is reported each time.
/// Events are reported as the text is read, so a sink may have received many, even a whole value, before the parse
/// fails.
template <class Unit, class Sink>
class Parser {
public:
    /// Creates a parser of the `n` units at `p`, which may be null if `n` is 0. It keeps `p` and a reference to `sink`.
    Parser(const Unit* p, size_t n, Utf8 utf8, Sink& sink) : begin_(p), at_(p), end_(p + n), utf8_(utf8), sink_(sink) {}

    /// Parses the whole text, which must be one JSON value with optional whitespace around it, and returns whether it
    /// succeeded. It must be called at most once, since a parser does not return to the start of its text.
    ///
    /// If the text is not valid JSON, or has a non-ASCII byte that `Utf8::No` forbids, `error` is set to a message,
    /// which ends in "at position N" unless it is "Unexpected end of JSON input". If the sink refused, the parser
    /// leaves `error` as it is. On success it is unchanged too.
    bool parse(std::string& error) {
        error_ = &error;
        skipWs();
        if (!parseDocument()) return false;
        skipWs();
        if (at_ != end_) return fail("Unexpected non-whitespace character after JSON");
        return true;
    }

private:
    // The text, owned by the caller. `at_` is the next unit to read.
    const Unit* begin_;
    const Unit* at_;
    const Unit* end_;
    Utf8 utf8_;
    Sink& sink_;                     // The caller's. It must outlive the parse.
    std::string* error_ = nullptr;   // The string given to `parse`. Null until then.
    std::vector<uint8_t> stack_;     // The open containers, innermost last: 'a' array, 'o' object. Never `[]` or `{}`.
    std::vector<uint16_t> scratch_;  // The last string that had to be decoded. A `Str` may point into it.
    std::string numText_;            // The text of a number being given to `strtod`.

    /// Returns whether `c` is one of the four characters JSON treats as whitespace.
    static bool isWs(unsigned c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

    /// Moves `at_` past any whitespace.
    void skipWs() {
        while (at_ != end_ && isWs(static_cast<unsigned>(*at_))) ++at_;
    }

    /// Sets the error to `what` followed by the position of `at_`, and returns false.
    bool fail(const char* what) {
        if (error_) {
            *error_ = what;
            *error_ += " at position ";
            *error_ += std::to_string(static_cast<size_t>(at_ - begin_));
        }
        return false;
    }

    /// Sets the error for a unit at `at_` that the grammar does not allow there, or for the end of the text if `at_` is
    /// there, and returns false.
    ///
    /// The message shows a printable ASCII character as itself and any other unit as `U+` and its value. That is the
    /// value of the unit, not of the character it is part of: for UTF-8, a single byte.
    bool unexpected() {
        if (at_ == end_) {
            if (error_) *error_ = "Unexpected end of JSON input";
            return false;
        }
        unsigned c = static_cast<unsigned>(*at_);
        std::string msg = "Unexpected token ";
        if (c >= 0x20 && c < 0x7F) {
            msg += '\'';
            msg += static_cast<char>(c);
            msg += '\'';
        } else {
            msg += "U+";
            static const char hex[] = "0123456789ABCDEF";
            for (int s = 12; s >= 0; s -= 4) msg += hex[(c >> s) & 0xF];
        }
        return fail(msg.c_str());
    }

    /// Parses one complete value starting at `at_`, with everything nested in it, and leaves `at_` just past it. The
    /// caller must have skipped any whitespace. Returns false if the text is not valid or the sink refused.
    bool parseDocument() {
        bool needValue = true;
        for (;;) {
            if (needValue) {
                if (at_ == end_) return unexpected();
                const unsigned c = static_cast<unsigned>(*at_);
                if (c == '{') {
                    ++at_;
                    if (!sink_.beginObject()) return false;
                    skipWs();
                    if (at_ != end_ && *at_ == '}') {
                        ++at_;
                        if (!sink_.endObject()) return false;
                    } else {
                        stack_.push_back('o');
                        if (!parseKeyColon()) return false;
                        skipWs();
                        continue;  // the member's value
                    }
                } else if (c == '[') {
                    ++at_;
                    if (!sink_.beginArray()) return false;
                    skipWs();
                    if (at_ != end_ && *at_ == ']') {
                        ++at_;
                        if (!sink_.endArray()) return false;
                    } else {
                        stack_.push_back('a');
                        continue;  // the first element
                    }
                } else if (!parseScalar(c)) {
                    return false;
                }
            }
            // A value is complete: close containers, or move to the next element or member.
            needValue = false;
            for (;;) {
                if (stack_.empty()) return true;
                skipWs();
                if (at_ == end_) return unexpected();
                const unsigned c = static_cast<unsigned>(*at_);
                if (stack_.back() == 'a') {
                    if (c == ',') {
                        ++at_;
                        skipWs();
                        needValue = true;
                        break;
                    }
                    if (c == ']') {
                        ++at_;
                        stack_.pop_back();
                        if (!sink_.endArray()) return false;
                        continue;
                    }
                    return unexpected();
                }
                if (c == ',') {
                    ++at_;
                    skipWs();
                    if (!parseKeyColon()) return false;
                    skipWs();
                    needValue = true;
                    break;
                }
                if (c == '}') {
                    ++at_;
                    stack_.pop_back();
                    if (!sink_.endObject()) return false;
                    continue;
                }
                return unexpected();
            }
        }
    }

    /// Parses a member's key and the colon after it, reporting the key to the sink. Whitespace before the key must have
    /// been skipped. Returns false if the text is not valid or the sink refused.
    bool parseKeyColon() {
        if (at_ == end_ || *at_ != '"') return unexpected();
        Str s;
        if (!lexString(s)) return false;
        if (!sink_.onKey(s)) return false;
        skipWs();
        if (at_ == end_ || *at_ != ':') return unexpected();
        ++at_;
        return true;
    }

    /// Moves `at_` past the `n` characters of `word`, or sets the error and returns false if the text does not have
    /// them there. If fewer than `n` units are left, the error is an unexpected end, whatever those units are.
    bool literal(const char* word, size_t n) {
        if (static_cast<size_t>(end_ - at_) < n) {
            at_ = end_;
            return unexpected();
        }
        for (size_t i = 0; i < n; ++i) {
            if (static_cast<unsigned>(at_[i]) != static_cast<unsigned char>(word[i])) {
                at_ += i;
                return unexpected();
            }
        }
        at_ += n;
        return true;
    }

    /// Parses the string, number, `true`, `false` or `null` at `at_` and reports it to the sink. `c` must be the unit
    /// at `at_`. Returns false if none of these is there, if it is not valid, or if the sink refused.
    bool parseScalar(unsigned c) {
        switch (c) {
        case '"': {
            Str s;
            if (!lexString(s)) return false;
            return sink_.onString(s);
        }
        case 't':
            return literal("true", 4) && sink_.onBool(true);
        case 'f':
            return literal("false", 5) && sink_.onBool(false);
        case 'n':
            return literal("null", 4) && sink_.onNull();
        default:
            if (c == '-' || (c >= '0' && c <= '9')) return lexNumber();
            return unexpected();
        }
    }

    // ---- Strings ---------------------------------------------------------------------------------------

    /// Returns the value of the hexadecimal digit `c`, of either case, or -1 if it is not one.
    static int hexVal(unsigned c) {
        if (c >= '0' && c <= '9') return static_cast<int>(c - '0');
        if (c >= 'a' && c <= 'f') return static_cast<int>(c - 'a' + 10);
        if (c >= 'A' && c <= 'F') return static_cast<int>(c - 'A' + 10);
        return -1;
    }

    /// Reads the string whose opening quote is at `at_` into `out`, and leaves `at_` past its closing quote. If the
    /// string is not valid, sets the error, returns false and leaves `out` unchanged.
    ///
    /// `out` may point into `scratch_`, so it is valid only until the next call.
    bool lexString(Str& out) {
        ++at_;  // the opening quote
        const Unit* start = at_;
        // Fast path: a string with no escape, no control character and, for bytes, nothing at or above 0x80 is
        // reported where it lies in the input.
        if constexpr (sizeof(Unit) == 1) {
            const Unit* q = at_;
            constexpr uint64_t ones = 0x0101010101010101ull, high = 0x8080808080808080ull;
            while (end_ - q >= 8) {
                uint64_t v;
                std::memcpy(&v, q, 8);
                // `special & high` is nonzero exactly when one of the 8 bytes is a quote, a backslash, below 0x20 or
                // at least 0x80. The loop below then finds which.
                const uint64_t quote = v ^ (ones * 0x22u), back = v ^ (ones * 0x5Cu);
                const uint64_t special = ((quote - ones) & ~quote) | ((back - ones) & ~back) | ((v - ones * 0x20u) & ~v) |
                                         v;
                if (special & high) break;
                q += 8;
            }
            while (q != end_) {
                const unsigned c = *q;
                if (c == '"') {
                    out.bytes = reinterpret_cast<const uint8_t*>(start);
                    out.units = nullptr;
                    out.len = static_cast<size_t>(q - start);
                    out.isBytes = true;
                    at_ = q + 1;
                    return true;
                }
                if (c == '\\' || c < 0x20 || c >= 0x80) break;
                ++q;
            }
            at_ = q;
        } else {
            const Unit* q = at_;
            bool ascii = true;
            while (q != end_) {
                const unsigned c = *q;
                if (c == '"') {
                    out.units = reinterpret_cast<const uint16_t*>(start);
                    out.bytes = nullptr;
                    out.len = static_cast<size_t>(q - start);
                    out.isBytes = false;
                    (void)ascii;
                    at_ = q + 1;
                    return true;
                }
                if (c == '\\' || c < 0x20) break;
                ++q;
            }
            at_ = q;
        }
        // Slow path: decode into UTF-16 units, beginning with those the fast path passed over.
        scratch_.clear();
        for (const Unit* r = start; r != at_; ++r) scratch_.push_back(static_cast<uint16_t>(*r));
        for (;;) {
            if (at_ == end_) {
                if (error_) *error_ = "Unterminated string in JSON at position " + std::to_string(static_cast<size_t>(at_ - begin_));
                return false;
            }
            const unsigned c = static_cast<unsigned>(*at_);
            if (c == '"') {
                ++at_;
                break;
            }
            if (c < 0x20) return fail("Bad control character in string literal");
            if (c == '\\') {
                ++at_;
                if (at_ == end_) return unexpected();
                const unsigned e = static_cast<unsigned>(*at_);
                switch (e) {
                case '"': scratch_.push_back('"'); break;
                case '\\': scratch_.push_back('\\'); break;
                case '/': scratch_.push_back('/'); break;
                case 'b': scratch_.push_back('\b'); break;
                case 'f': scratch_.push_back('\f'); break;
                case 'n': scratch_.push_back('\n'); break;
                case 'r': scratch_.push_back('\r'); break;
                case 't': scratch_.push_back('\t'); break;
                case 'u': {
                    if (end_ - at_ < 5) {
                        at_ = end_;
                        return fail("Bad Unicode escape in JSON");
                    }
                    int v = 0;
                    for (int k = 1; k <= 4; ++k) {
                        const int d = hexVal(static_cast<unsigned>(at_[k]));
                        if (d < 0) {
                            at_ += k;
                            return fail("Bad Unicode escape in JSON");
                        }
                        v = v * 16 + d;
                    }
                    scratch_.push_back(static_cast<uint16_t>(v));
                    at_ += 4;
                    break;
                }
                default:
                    return fail("Bad escaped character in JSON");
                }
                ++at_;
                continue;
            }
            if constexpr (sizeof(Unit) == 1) {
                if (c >= 0x80) {
                    if (utf8_ == Utf8::No) return fail("A non-ASCII byte in ASCII input");
                    uint32_t cp;
                    size_t len;
                    if (!decodeUtf8(at_, static_cast<size_t>(end_ - at_), cp, len)) return fail("Invalid UTF-8 in JSON");
                    if (cp >= 0x10000) {
                        cp -= 0x10000;
                        scratch_.push_back(static_cast<uint16_t>(0xD800 + (cp >> 10)));
                        scratch_.push_back(static_cast<uint16_t>(0xDC00 + (cp & 0x3FF)));
                    } else {
                        scratch_.push_back(static_cast<uint16_t>(cp));
                    }
                    at_ += len;
                    continue;
                }
            }
            scratch_.push_back(static_cast<uint16_t>(c));
            ++at_;
        }
        out.units = scratch_.data();
        out.bytes = nullptr;
        out.len = scratch_.size();
        out.isBytes = false;
        return true;
    }

    /// Decodes the character of two to four UTF-8 bytes at the start of the `n` bytes at `p`, setting `cp` to its code
    /// point and `len` to its length in bytes. `n` must be at least 1.
    ///
    /// Returns false, with `cp` and `len` unchanged, if there is none. Overlong sequences, surrogates and values above
    /// U+10FFFF are refused.
    static bool decodeUtf8(const Unit* p, size_t n, uint32_t& cp, size_t& len) {
        auto cont = [&](size_t k, unsigned lo, unsigned hi) { return k < n && p[k] >= lo && p[k] <= hi; };
        const unsigned c = p[0];
        if (c >= 0xC2 && c <= 0xDF && cont(1, 0x80, 0xBF)) {
            cp = ((c & 0x1Fu) << 6) | (p[1] & 0x3Fu);
            len = 2;
            return true;
        }
        if (c >= 0xE0 && c <= 0xEF && cont(1, c == 0xE0 ? 0xA0 : 0x80, c == 0xED ? 0x9F : 0xBF) && cont(2, 0x80, 0xBF)) {
            cp = ((c & 0x0Fu) << 12) | ((p[1] & 0x3Fu) << 6) | (p[2] & 0x3Fu);
            len = 3;
            return true;
        }
        if (c >= 0xF0 && c <= 0xF4 && cont(1, c == 0xF0 ? 0x90 : 0x80, c == 0xF4 ? 0x8F : 0xBF) && cont(2, 0x80, 0xBF) &&
            cont(3, 0x80, 0xBF)) {
            cp = ((c & 0x07u) << 18) | ((p[1] & 0x3Fu) << 12) | ((p[2] & 0x3Fu) << 6) | (p[3] & 0x3Fu);
            len = 4;
            return true;
        }
        return false;
    }

    // ---- Numbers ---------------------------------------------------------------------------------------

    /// The powers of ten that a double holds exactly, indexed by exponent.
    static constexpr double kPow10[] = {1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,  1e8,  1e9,  1e10, 1e11,
                                        1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22};

    /// Parses the number at `at_`, which must be at a `-` or a digit, and reports it to the sink as an `int64_t` or a
    /// double. Returns false if it is not valid or the sink refused.
    ///
    /// The digits are gathered in an integer as they are read. That is enough for an `int64_t`, and for many
    /// decimals, which then take at most one multiplication or division. The rest are read again by `slowFloat`.
    bool lexNumber() {
        const Unit* start = at_;
        bool neg = false;
        if (*at_ == '-') {
            neg = true;
            ++at_;
        }
        if (at_ == end_) return unexpected();
        // Integer part.
        uint64_t mant = 0;
        int digits = 0;       // digits accumulated in `mant`, leading zeros not counted
        int dropped = 0;      // integer digits not accumulated (beyond 19)
        int intDigits = 0;
        if (*at_ == '0') {
            ++at_;
            intDigits = 1;
        } else if (*at_ >= '1' && *at_ <= '9') {
            while (at_ != end_ && *at_ >= '0' && *at_ <= '9') {
                if (digits < 19) {
                    mant = mant * 10 + static_cast<uint64_t>(*at_ - '0');
                    ++digits;
                } else {
                    ++dropped;
                }
                ++intDigits;
                ++at_;
            }
        } else {
            return unexpected();
        }
        bool isFloat = false;
        int fracDigits = 0;   // fraction digits accumulated in `mant`
        bool fracLost = false;
        if (at_ != end_ && *at_ == '.') {
            isFloat = true;
            ++at_;
            if (at_ == end_ || !(*at_ >= '0' && *at_ <= '9')) return unexpected();
            while (at_ != end_ && *at_ >= '0' && *at_ <= '9') {
                if (digits < 19 && (mant != 0 || *at_ != '0' || true)) {
                    if (digits < 19) {
                        mant = mant * 10 + static_cast<uint64_t>(*at_ - '0');
                        if (mant != 0) ++digits;
                        ++fracDigits;
                    }
                } else {
                    fracLost = true;
                }
                ++at_;
            }
        }
        int exp = 0;
        bool expBig = false;
        if (at_ != end_ && (*at_ == 'e' || *at_ == 'E')) {
            isFloat = true;
            ++at_;
            bool expNeg = false;
            if (at_ != end_ && (*at_ == '+' || *at_ == '-')) {
                expNeg = *at_ == '-';
                ++at_;
            }
            if (at_ == end_ || !(*at_ >= '0' && *at_ <= '9')) return unexpected();
            while (at_ != end_ && *at_ >= '0' && *at_ <= '9') {
                if (exp < 100000) exp = exp * 10 + (*at_ - '0');
                else expBig = true;
                ++at_;
            }
            if (expNeg) exp = -exp;
        }
        if (!isFloat) {
            // `-0` is reported as a double because an integer has no negative zero.
            if (dropped == 0 && intDigits <= 19) {
                if (neg) {
                    if (mant == 0) return sink_.onFloat(-0.0);
                    if (mant <= 9223372036854775808ull)
                        return sink_.onInt(mant == 9223372036854775808ull ? INT64_MIN : -static_cast<int64_t>(mant));
                } else if (mant <= 9223372036854775807ull) {
                    return sink_.onInt(static_cast<int64_t>(mant));
                }
            }
            return sink_.onFloat(slowFloat(start));
        }
        // A significand of at most 15 digits and a power of ten up to 10^22 are both exact as doubles, so the one
        // multiplication or division is the only rounding.
        if (!fracLost && dropped == 0 && !expBig && digits <= 15) {
            const int e = exp - fracDigits;
            if (mant == 0) return sink_.onFloat(neg ? -0.0 : 0.0);
            if (e >= 0 && e <= 22) {
                const double v = static_cast<double>(mant) * kPow10[e];
                return sink_.onFloat(neg ? -v : v);
            }
            if (e < 0 && e >= -22) {
                const double v = static_cast<double>(mant) / kPow10[-e];
                return sink_.onFloat(neg ? -v : v);
            }
        }
        return sink_.onFloat(slowFloat(start));
    }

    /// Returns the double that `strtod` reads from the text between `start` and `at_`, which must be a number. A
    /// magnitude too large for a double gives an infinity, and one too small gives 0 or a subnormal.
    ///
    /// `strtod` uses the decimal point of the current C locale. It must be `.`, as in the "C" locale, or a fraction and
    /// what follows it are ignored.
    double slowFloat(const Unit* start) {
        numText_.clear();
        for (const Unit* r = start; r != at_; ++r) numText_.push_back(static_cast<char>(*r));
        return std::strtod(numText_.c_str(), nullptr);
    }
};

/// Parses the `n` bytes at `p` as one JSON text, reporting it to `sink`, and returns whether that succeeded. `utf8`
/// says whether non-ASCII characters are accepted. `p` may be null if `n` is 0.
///
/// `Parser` describes what a sink provides and what must hold during the call. `Parser::parse` describes `error`,
/// whose positions count bytes here.
template <class Sink>
bool parseBytes(const uint8_t* p, size_t n, Utf8 utf8, Sink& sink, std::string& error) {
    Parser<uint8_t, Sink> parser(p, n, utf8, sink);
    return parser.parse(error);
}

/// Parses the `n` UTF-16 units at `p` as one JSON text, reporting it to `sink`, and returns whether that succeeded. `p`
/// may be null if `n` is 0.
///
/// `Parser` describes what a sink provides and what must hold during the call. `Parser::parse` describes `error`,
/// whose positions count UTF-16 units here.
template <class Sink>
bool parseUnits(const uint16_t* p, size_t n, Sink& sink, std::string& error) {
    Parser<uint16_t, Sink> parser(p, n, Utf8::No, sink);
    return parser.parse(error);
}

}  // namespace JsonLex
}  // namespace Elm

#endif  // ECO_JSON_LEX_H
