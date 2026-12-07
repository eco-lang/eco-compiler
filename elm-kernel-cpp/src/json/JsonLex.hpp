//===- JsonLex.hpp - The JSON lexer and parser, over any sink --------------===//
//
// Parses JSON text as JavaScript's `JSON.parse` does, and reports what it finds to a sink: the heap sink
// (JsonParse.cpp) builds `Json.Value`s, the tape sink (JsonTape.hpp) a C++ tree for code that runs without
// the Elm heap (port payload checks, heap config files). plans/json-value-native-representation.md.
//
// The input is one of:
//   - bytes that are all below 0x80 (an ASCII Elm String in a UTF-8 form): `parseBytes(..., Utf8::No)`;
//   - UTF-8 from a host (a port, flags, a file), validated: `parseBytes(..., Utf8::Yes)`;
//   - UTF-16 units (any other Elm String): `parseUnits`.
// A string reaches the sink as ASCII bytes when it has no escape and no non-ASCII character (pointing into
// the input), and otherwise as UTF-16 units in a scratch buffer, a `\uXXXX` lone surrogate kept as that one
// unit, as JavaScript keeps it.
//
// Numbers: an integer of up to 18 digits is exact; one of 19 digits is an Int when it fits i64; a decimal
// with at most 15 significant digits and a power-of-ten exponent within +-22 is exact by one multiply or
// divide; anything else goes through `strtod`. An integer outside i64 becomes a Float, as does `-0`;
// overflow gives +-Infinity and underflow 0 or a subnormal, as `JSON.parse` does.
//
// It is iterative, with an explicit stack of open containers, so the nesting depth is bounded by memory
// only. Errors give a message with a position (in input units).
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

/// A string as the lexer hands it to a sink: ASCII bytes, or UTF-16 units. Valid only during the call.
struct Str {
    const uint8_t* bytes = nullptr;   // when `isBytes`: `len` bytes, all below 0x80
    const uint16_t* units = nullptr;  // otherwise: `len` UTF-16 units
    size_t len = 0;
    bool isBytes = true;
};

enum class Utf8 { No, Yes };

/// Parses the `n` units at `p` into `sink`. Returns true, or false with `error` set ("message at position
/// N") or with the sink's own refusal (a sink method returned false; `error` is then left as the sink set
/// it). `Unit` is `uint8_t` or `uint16_t`.
///
/// A sink provides: `bool onNull()`, `bool onBool(bool)`, `bool onInt(int64_t)`, `bool onFloat(double)`,
/// `bool onString(const Str&)`, `bool onKey(const Str&)`, `bool beginArray()`, `bool endArray()`,
/// `bool beginObject()`, `bool endObject()`.
template <class Unit, class Sink>
class Parser {
public:
    Parser(const Unit* p, size_t n, Utf8 utf8, Sink& sink) : begin_(p), at_(p), end_(p + n), utf8_(utf8), sink_(sink) {}

    bool parse(std::string& error) {
        error_ = &error;
        skipWs();
        if (!parseDocument()) return false;
        skipWs();
        if (at_ != end_) return fail("Unexpected non-whitespace character after JSON");
        return true;
    }

private:
    const Unit* begin_;
    const Unit* at_;
    const Unit* end_;
    Utf8 utf8_;
    Sink& sink_;
    std::string* error_ = nullptr;
    std::vector<uint8_t> stack_;  // 'a' array, 'o' object
    std::vector<uint16_t> scratch_;
    std::string numText_;

    static bool isWs(unsigned c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

    void skipWs() {
        while (at_ != end_ && isWs(static_cast<unsigned>(*at_))) ++at_;
    }

    bool fail(const char* what) {
        if (error_) {
            *error_ = what;
            *error_ += " at position ";
            *error_ += std::to_string(static_cast<size_t>(at_ - begin_));
        }
        return false;
    }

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

    // The value at `at_`, then every value until the top-level one is complete.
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

    static int hexVal(unsigned c) {
        if (c >= '0' && c <= '9') return static_cast<int>(c - '0');
        if (c >= 'a' && c <= 'f') return static_cast<int>(c - 'a' + 10);
        if (c >= 'A' && c <= 'F') return static_cast<int>(c - 'A' + 10);
        return -1;
    }

    // Lexes the string at `at_` (a `"`), leaving `at_` past its closing quote.
    bool lexString(Str& out) {
        ++at_;  // the opening quote
        const Unit* start = at_;
        // Fast path: no escape, no control character and, for bytes, nothing at or above 0x80.
        if constexpr (sizeof(Unit) == 1) {
            const Unit* q = at_;
            constexpr uint64_t ones = 0x0101010101010101ull, high = 0x8080808080808080ull;
            while (end_ - q >= 8) {
                uint64_t v;
                std::memcpy(&v, q, 8);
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
        // Slow path: decode into UTF-16 units from `start`.
        scratch_.clear();
        for (const Unit* r = start; r != at_; ++r) scratch_.push_back(static_cast<uint16_t>(*r));
        // `at_` is at the first unit the fast path did not take.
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

    // Decodes one well-formed UTF-8 sequence at `p` (no overlongs, no surrogates, at most U+10FFFF).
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

    static constexpr double kPow10[] = {1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,  1e8,  1e9,  1e10, 1e11,
                                        1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22};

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
        int digits = 0;       // significant digits accumulated in `mant`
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
            // An integer: exact when it fits i64; -0 is a Float.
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
        // A decimal: exact by one multiply or divide when the significand fits 53 bits (<= 15 digits here)
        // and the power of ten is exact (|e| <= 22).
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

    // Reads the number text from `start` to `at_` with `strtod` (the C locale; +-HUGE_VAL on overflow, 0 or a
    // subnormal on underflow, as JavaScript's Number gives).
    double slowFloat(const Unit* start) {
        numText_.clear();
        for (const Unit* r = start; r != at_; ++r) numText_.push_back(static_cast<char>(*r));
        return std::strtod(numText_.c_str(), nullptr);
    }
};

/// Parses `n` bytes (ASCII, or host UTF-8 when `utf8` is `Utf8::Yes`) into `sink`.
template <class Sink>
bool parseBytes(const uint8_t* p, size_t n, Utf8 utf8, Sink& sink, std::string& error) {
    Parser<uint8_t, Sink> parser(p, n, utf8, sink);
    return parser.parse(error);
}

/// Parses `n` UTF-16 units into `sink`.
template <class Sink>
bool parseUnits(const uint16_t* p, size_t n, Sink& sink, std::string& error) {
    Parser<uint16_t, Sink> parser(p, n, Utf8::No, sink);
    return parser.parse(error);
}

}  // namespace JsonLex
}  // namespace Elm

#endif  // ECO_JSON_LEX_H
