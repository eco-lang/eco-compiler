//===- JsonWrite.hpp - A small streaming JSON writer for eco-test ----------===//
//
// eco-test writes JSON of its own: the generated project's `elm.json`, and (plan 11) the run's records,
// summary and JSON reports. This header-only writer appends the text to a `std::string` as it is called,
// with no document tree in between, so a writer of many records holds only the current one.
//
// Two layouts:
//   - indent 0: no whitespace at all, as `JSON.stringify(value)` writes it (one record per line);
//   - indent N > 0: each member and element on its own line, indented N spaces per level, with ": " after a
//     key, and an empty object or array written `{}` / `[]`, as `JSON.stringify(value, null, N)` writes it,
//     which is also the layout `elm` and `eco` give `elm.json` with N = 4.
//
// Strings are escaped as `JSON.stringify` escapes them (and as `Elm::JsonTape`'s printer does): `\" \\ \n \r
// \t \b \f`, other control characters as `\u00XX`, and a lone surrogate held as its three WTF-8 bytes as
// `\uDXXX`. Every other byte is copied, so UTF-8 text stays UTF-8.
//
// The writer checks its own use with assertions only (a key outside an object, a value with no key in an
// object, an unclosed container at `finish`); it is driven by eco-test's own code, never by input.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TEST_JSON_WRITE_H
#define ECO_TEST_JSON_WRITE_H

#include <cassert>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Elm::EcoTest {

/**
 * Appends one JSON value to a string, a token at a time.
 *
 * Containers are opened with `beginObject`/`beginArray` and closed with `end`. Inside an object each value
 * is preceded by `key`. The writer adds the commas, line breaks and indentation itself.
 */
class JsonWriter {
public:
    // Starts a writer that appends to `out`, in the layout `indent` selects (see the file comment).
    explicit JsonWriter(std::string& out, int indent = 0) : out_(out), indent_(indent) {}

    // Opens an object as the next value.
    JsonWriter& beginObject() {
        beforeValue();
        out_.push_back('{');
        stack_.push_back(Level{true, 0, false});
        return *this;
    }

    // Opens an array as the next value.
    JsonWriter& beginArray() {
        beforeValue();
        out_.push_back('[');
        stack_.push_back(Level{false, 0, false});
        return *this;
    }

    // Closes the innermost open object or array.
    JsonWriter& end() {
        assert(!stack_.empty());
        const Level level = stack_.back();
        assert(!level.keyPending);
        stack_.pop_back();
        if (level.count > 0) {
            newline(stack_.size());
        }
        out_.push_back(level.object ? '}' : ']');
        return *this;
    }

    // Writes the key of the next member of the innermost open object.
    JsonWriter& key(std::string_view name) {
        assert(!stack_.empty() && stack_.back().object && !stack_.back().keyPending);
        Level& level = stack_.back();
        if (level.count > 0) {
            out_.push_back(',');
        }
        newline(stack_.size());
        quote(name, out_);
        out_ += indent_ > 0 ? ": " : ":";
        level.keyPending = true;
        return *this;
    }

    // Writes a string value.
    JsonWriter& string(std::string_view text) {
        beforeValue();
        quote(text, out_);
        return *this;
    }

    // Writes a signed integer value.
    JsonWriter& integer(int64_t value) {
        beforeValue();
        out_ += std::to_string(value);
        return *this;
    }

    // Writes an unsigned integer value.
    JsonWriter& unsignedInteger(uint64_t value) {
        beforeValue();
        out_ += std::to_string(value);
        return *this;
    }

    // Writes `true` or `false`.
    JsonWriter& boolean(bool value) {
        beforeValue();
        out_ += value ? "true" : "false";
        return *this;
    }

    // Writes `null`.
    JsonWriter& null() {
        beforeValue();
        out_ += "null";
        return *this;
    }

    // Writes `text`, which the caller guarantees is one complete JSON value (a number formatted as
    // JavaScript formats it, for instance), unchanged.
    JsonWriter& raw(std::string_view text) {
        beforeValue();
        out_ += text;
        return *this;
    }

    // Tells whether every opened container has been closed.
    bool finished() const { return stack_.empty(); }

    // Appends `text` to `out` as a JSON string literal, escaped as the file comment describes.
    static void quote(std::string_view text, std::string& out) {
        static const char hex[] = "0123456789abcdef";
        out.push_back('"');
        for (size_t i = 0; i < text.size(); ++i) {
            const unsigned char c = static_cast<unsigned char>(text[i]);
            switch (c) {
                case '"':
                    out += "\\\"";
                    break;
                case '\\':
                    out += "\\\\";
                    break;
                case '\n':
                    out += "\\n";
                    break;
                case '\r':
                    out += "\\r";
                    break;
                case '\t':
                    out += "\\t";
                    break;
                case '\b':
                    out += "\\b";
                    break;
                case '\f':
                    out += "\\f";
                    break;
                default:
                    if (c < 0x20) {
                        out += "\\u00";
                        out.push_back(hex[c >> 4]);
                        out.push_back(hex[c & 0xF]);
                    } else if (c == 0xED && i + 2 < text.size() && static_cast<unsigned char>(text[i + 1]) >= 0xA0) {
                        // A lone surrogate, held as its WTF-8 bytes.
                        const unsigned u = 0xD000u | ((static_cast<unsigned char>(text[i + 1]) & 0x3Fu) << 6) |
                                           (static_cast<unsigned char>(text[i + 2]) & 0x3Fu);
                        out += "\\u";
                        for (int shift = 12; shift >= 0; shift -= 4) {
                            out.push_back(hex[(u >> shift) & 0xF]);
                        }
                        i += 2;
                    } else {
                        out.push_back(static_cast<char>(c));
                    }
                    break;
            }
        }
        out.push_back('"');
    }

private:
    /**
     * One open container.
     */
    struct Level {
        bool object;      // True for an object, false for an array.
        size_t count;     // Members or elements written so far.
        bool keyPending;  // An object's key has been written and its value has not.
    };

    // Writes the separator and line break that come before a value: after a key in an object, or between
    // the elements of an array.
    void beforeValue() {
        if (stack_.empty()) {
            return;
        }
        Level& level = stack_.back();
        if (level.object) {
            assert(level.keyPending);
            level.keyPending = false;
        } else {
            if (level.count > 0) {
                out_.push_back(',');
            }
            newline(stack_.size());
        }
        ++level.count;
    }

    // Starts a new line indented for `depth` levels, in the indented layout only.
    void newline(size_t depth) {
        if (indent_ <= 0) {
            return;
        }
        out_.push_back('\n');
        out_.append(depth * static_cast<size_t>(indent_), ' ');
    }

    std::string& out_;          // The text written so far.
    int indent_;                // Spaces per level, or 0 for no whitespace.
    std::vector<Level> stack_;  // The open containers, innermost last.
};

} // namespace Elm::EcoTest

#endif // ECO_TEST_JSON_WRITE_H
