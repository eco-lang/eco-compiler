//===- JsonWrite.hpp - A small streaming JSON writer for eco-test ----------===//
//
// eco-test produces JSON text, some of it one record to a line and some of it indented. This component writes both,
// without first building a tree of the document in memory.
//
// It is one class, `JsonWriter`, which appends to a `std::string` as it is called. The caller names the tokens in the
// order they appear in the text, and the writer supplies what goes between them: commas, colons, line breaks and
// indentation. For that it keeps a record of the containers (objects and arrays) that are open, and of how far the
// writing of each has come.
//
// There are two layouts, chosen by the number of spaces to indent by:
//   - compact, for 0 or less: the writer adds no whitespace, as `JSON.stringify(value)` lays a value out;
//   - indented, for N > 0: each member and element starts on a line of its own, indented by N spaces per level, and so
//     does the closing bracket of a container that is not empty. An empty one is written `{}` or `[]`. A space follows
//     the colon of a key. For N up to 10, this is the layout of `JSON.stringify(value, null, N)`, except that text
//     given to `raw` keeps its own layout.
//
// The writer does not promise valid JSON. It checks the order of the calls with assertions only, and there are
// mistakes that it does not look for. The comment on `JsonWriter` gives examples.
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

/// A writer of one JSON value, which appends the value's text to a string one token at a time.
///
/// `beginObject` and `beginArray` open a container, and `end` closes the innermost open one. Directly inside an
/// object, each value must be preceded by a call to `key`. The non-static functions that write a token return this same
/// writer, so that calls can be chained.
///
/// The writer refers to the string it was given and does not own it, so the string must outlive the writer's use. Text
/// passed to the writer must not be a view into that string, which may reallocate while the text is being written. A
/// copy of a writer appends to the same string but keeps its own record of the open containers, so only one of the two
/// can go on with the value. A writer that has been moved from must not be used again.
///
/// Some errors of the caller are checked, by assertions only: a key outside an object or straight after another key, a
/// value in an object without a key, and an `end` that has nothing to close or follows a key without a value. Among
/// those not checked at all are a second value after the first is complete, a key repeated in one object, and a
/// container left open, for which the caller can ask `finished`.
class JsonWriter {
public:
    /// Creates a writer that appends to `out`, after anything already there.
    ///
    /// `indent` is the number of spaces to indent by per level. With 0 or less, the writer adds no whitespace. The
    /// writer keeps a reference to `out`, which must outlive its use.
    explicit JsonWriter(std::string& out, int indent = 0) : out_(out), indent_(indent) {}

    /// Opens an object as the next value. Its members follow, up to the matching `end`.
    JsonWriter& beginObject() {
        beforeValue();
        out_.push_back('{');
        stack_.push_back(Level{true, 0, false});
        return *this;
    }

    /// Opens an array as the next value. Its elements follow, up to the matching `end`.
    JsonWriter& beginArray() {
        beforeValue();
        out_.push_back('[');
        stack_.push_back(Level{false, 0, false});
        return *this;
    }

    /// Closes the innermost open object or array. There must be one, and if it is an object, its last key must have
    /// been given a value.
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

    /// Writes `name`, quoted and escaped as by `quote`, as the key of the next member. The innermost open container
    /// must be an object, and the next call must write or open the member's value.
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

    /// Writes `text` as a string value, quoted and escaped as by `quote`.
    JsonWriter& string(std::string_view text) {
        beforeValue();
        quote(text, out_);
        return *this;
    }

    /// Writes a signed integer value in decimal, with all its digits.
    JsonWriter& integer(int64_t value) {
        beforeValue();
        out_ += std::to_string(value);
        return *this;
    }

    /// Writes an unsigned integer value in decimal, with all its digits.
    JsonWriter& unsignedInteger(uint64_t value) {
        beforeValue();
        out_ += std::to_string(value);
        return *this;
    }

    /// Writes `true` or `false`.
    JsonWriter& boolean(bool value) {
        beforeValue();
        out_ += value ? "true" : "false";
        return *this;
    }

    /// Writes `null`.
    JsonWriter& null() {
        beforeValue();
        out_ += "null";
        return *this;
    }

    /// Writes `text` unchanged as the next value, such as a number the caller has formatted itself. `text` must be one
    /// complete JSON value. This is not checked, and `text` is not indented to match the layout.
    JsonWriter& raw(std::string_view text) {
        beforeValue();
        out_ += text;
        return *this;
    }

    /// Returns whether no container is open. This is also true before anything has been written, so it does not show
    /// that there is a value.
    bool finished() const { return stack_.empty(); }

    /// Appends `text` to `out` as a JSON string literal, with its quotes. `text` should be UTF-8, which is not checked,
    /// and must not be a view into `out`.
    ///
    /// The escapes are `\"`, `\\`, `\n`, `\r`, `\t`, `\b` and `\f`, and `\u00xx` for the other characters below U+0020,
    /// with the hexadecimal digits in lower case. `JSON.stringify` uses the same ones. The rest of a well-formed UTF-8
    /// text is copied as it is.
    ///
    /// UTF-8 cannot hold a surrogate, but `text` may hold one as three bytes in the manner of UTF-8. It is written as
    /// `\udxxx`, which is how `JSON.stringify` writes a lone surrogate. A pair held as two such sequences is written as
    /// two escapes. In text that is malformed in other ways, bytes that do not encode a surrogate may also be replaced
    /// by a `\u` escape.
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
                        // This is meant for a surrogate held as three bytes. The condition does not check that the
                        // second byte is at most 0xBF, or anything about the third.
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
    /// One open container, and how far the writing of it has come.
    struct Level {
        bool object;      ///< True for an object, false for an array.
        size_t count;     ///< Values begun so far. A member is counted at its value, not at its key.
        bool keyPending;  ///< An object's key has been written and its value has not.
    };

    /// Prepares for a value about to be written, and counts it in the innermost open container.
    ///
    /// In an array this writes the comma, if one is needed, and starts the element's line. In an object it writes
    /// nothing, because `key` has already written what comes before the value. Outside any container it does nothing.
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

    /// Starts a new line indented by `depth` levels. In the compact layout it does nothing.
    void newline(size_t depth) {
        if (indent_ <= 0) {
            return;
        }
        out_.push_back('\n');
        out_.append(depth * static_cast<size_t>(indent_), ' ');
    }

    std::string& out_;          ///< The string appended to. Not owned, and must outlive the use of this writer.
    int indent_;                ///< Spaces per level. 0 or less selects the compact layout.
    std::vector<Level> stack_;  ///< The open containers, innermost last.
};

} // namespace Elm::EcoTest

#endif // ECO_TEST_JSON_WRITE_H
