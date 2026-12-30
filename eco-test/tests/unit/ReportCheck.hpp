//===- ReportCheck.hpp - Readers of eco-test's reports for the unit tests -----===//
//
// The unit tests check the facts in a report, not its bytes. The reference for each test's outcome, and for what the
// machine-readable formats contain, is elm-test-rs, another test runner for Elm. eco-test is free to change the layout
// and wording of its console report. To check facts, a test needs the report as data, and this header turns each format
// into data:
//
//   - `readNdjson` reads the json report, which is NDJSON: one JSON document per line.
//   - `readJson` reads the exercism report, which is a single JSON document.
//   - `readXml` reads the junit report, which is XML.
//   - `consoleCount` finds one of the totals in a console report's summary, such as the number after `Passed:`.
//     `stripAnsi` takes the colours out of a report first.
//
// The JSON readers use `JsonTape`. `member`, `stringMember`, `elements` and `stringsMember` look things up in its
// documents. Most of the header is a small XML parser, `detail::XmlReader`. It reads a subset: one optional
// `<?xml ...?>` declaration, elements, attributes, character data, comments inside the root element, the five
// predefined entities and character references. A CDATA section, a doctype and a comment outside the root element are
// errors.
//
// Within the subset it rejects a `<` or a bare `&` in an attribute value, a bare `&` in text, a value without its
// closing quote, mismatched tags, a repeated attribute, and the control characters that XML 1.0 forbids. It is not a
// full check that a document is well-formed. Among what it accepts and XML does not: any text between a leading `<?xml`
// and the next `?>` whose characters pass the same checks as the rest, whitespace before the `<?xml`, U+FFFE and
// U+FFFF, `]]>` in text, `--` inside a comment, and some invalid UTF-8, namely overlong forms of three or four bytes,
// encoded surrogates, and values above U+10FFFF whose first byte is F4.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TEST_UNIT_REPORT_CHECK_H
#define ECO_TEST_UNIT_REPORT_CHECK_H

#include "json/JsonTape.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <regex>
#include <string>
#include <utility>
#include <vector>

namespace Elm::EcoTest::ReportCheck {

using Elm::JsonTape::Document;
using Elm::JsonTape::Node;
using Elm::JsonTape::Type;
using Elm::JsonTape::kNone;

// ========== JSON ==========

/// A parsed JSON document, or the reason it did not parse.
struct Json {
    Document doc;
    std::string error;  ///< Empty when the text parsed.
    /// Returns whether there is a document to read. A `Json` that nothing was parsed into has none.
    bool ok() const { return error.empty() && !doc.nodes.empty(); }
};

/// Parses `text` as one JSON document. On failure the result has an empty document and a non-empty `error`.
/// `Document::parse` says what it needs of the C locale.
inline Json readJson(const std::string& text) {
    Json j;
    if (!j.doc.parse(text.data(), text.size(), j.error) && j.error.empty()) {
        j.error = "does not parse";
    }
    return j;
}

/// The lines of an NDJSON report, each parsed as a document of its own, and what was wrong with the report.
///
/// An empty line, or one that does not parse, is missing from `lines`, so the lines after it have a lower index there.
struct Ndjson {
    std::vector<std::shared_ptr<Json>> lines;  ///< The lines that parsed, in order. `readNdjson` adds no null pointer.
    std::vector<std::string> errors;           ///< One message for each fault, empty for a good report.
};

/// Parses each line of `text` as a JSON document.
///
/// An empty line, a line that does not parse and a last line with no newline are each an error, and reading goes on
/// after one. A last line with no newline is still parsed. An empty `text` has no lines and no errors.
inline Ndjson readNdjson(const std::string& text) {
    Ndjson out;
    std::size_t at = 0;
    std::size_t n = 0;
    while (at < text.size()) {
        std::size_t nl = text.find('\n', at);
        if (nl == std::string::npos) {
            out.errors.push_back("the last line has no newline");
            nl = text.size();
        }
        ++n;
        const std::string line = text.substr(at, nl - at);
        at = nl + 1;
        if (line.empty()) {
            out.errors.push_back("line " + std::to_string(n) + " is empty");
            continue;
        }
        auto j = std::make_shared<Json>(readJson(line));
        if (!j->ok()) {
            out.errors.push_back("line " + std::to_string(n) + ": " + j->error + ": " + line.substr(0, 200));
            continue;
        }
        out.lines.push_back(std::move(j));
    }
    return out;
}

/// Returns the value of member `name` of `obj`, or a null pointer if there is none or `obj` is not an Object. If the
/// name is repeated, the last member counts.
///
/// `obj` must be a node of `d`. The pointer is into `d`, and is valid for as long as a reference from `Document::at`.
inline const Node* member(const Document& d, const Node& obj, const std::string& name) {
    if (obj.type != Type::Object) {
        return nullptr;
    }
    const uint32_t i = d.member(obj, name);
    return i == kNone ? nullptr : &d.at(i);
}

/// Returns the text of member `name` of `obj`, a node of `d`. The result is `std::nullopt` if `member` finds nothing or
/// the value is not a String.
inline std::optional<std::string> stringMember(const Document& d, const Node& obj, const std::string& name) {
    const Node* n = member(d, obj, name);
    if (!n || n->type != Type::String) {
        return std::nullopt;
    }
    return n->text;
}

/// Returns the elements of `arr`, a node of `d`, in order. There are none if `arr` is not an Array.
///
/// The pointers are not null. They are into `d`, and are valid for as long as a reference from `Document::at`.
inline std::vector<const Node*> elements(const Document& d, const Node& arr) {
    std::vector<const Node*> out;
    if (arr.type != Type::Array) {
        return out;
    }
    for (uint32_t c = arr.first; c != kNone; c = d.at(c).next) {
        out.push_back(&d.at(c));
    }
    return out;
}

/// Returns the text of each String in the Array that is member `name` of `obj`, a node of `d`. Elements of other types
/// are left out without an error. The result is `std::nullopt` if `member` finds nothing or the value is not an Array.
inline std::optional<std::vector<std::string>> stringsMember(const Document& d, const Node& obj,
                                                             const std::string& name) {
    const Node* n = member(d, obj, name);
    if (!n || n->type != Type::Array) {
        return std::nullopt;
    }
    std::vector<std::string> out;
    for (const Node* e : elements(d, *n)) {
        if (e->type == Type::String) {
            out.push_back(e->text);
        }
    }
    return out;
}

/// Returns `labels` joined with " / ". A label that contains " / " is not escaped, so two lists can give the same text.
inline std::string joinLabels(const std::vector<std::string>& labels) {
    std::string s;
    for (std::size_t i = 0; i < labels.size(); ++i) {
        s += (i ? " / " : "") + labels[i];
    }
    return s;
}

// ========== XML ==========

/// One XML element and what is inside it, apart from comments.
struct XmlElement {
    std::string name;
    std::vector<std::pair<std::string, std::string>> attributes;  ///< Names and values, with references decoded.
    std::vector<XmlElement> children;
    /// The character data directly inside this element, with references decoded. Text before, between and after the
    /// children is run together, whitespace included. The children's own text is not part of it.
    std::string text;

    /// Returns the value of attribute `key`, or `std::nullopt` if the element does not have it.
    std::optional<std::string> attribute(const std::string& key) const {
        for (const auto& [k, v] : attributes) {
            if (k == key) {
                return v;
            }
        }
        return std::nullopt;
    }

    /// Returns the children named `childName`, in order. Deeper descendants are not searched.
    ///
    /// The pointers are not null. They are into `children`, and are valid until it is changed or destroyed.
    std::vector<const XmlElement*> childrenNamed(const std::string& childName) const {
        std::vector<const XmlElement*> out;
        for (const XmlElement& c : children) {
            if (c.name == childName) {
                out.push_back(&c);
            }
        }
        return out;
    }
};

/// A parsed XML document, or the first error found in it.
struct Xml {
    XmlElement root;    ///< Holds only what was read before the error, if there is one.
    std::string error;  ///< Empty when the text parsed.
    /// Returns whether `error` is empty.
    bool ok() const { return error.empty(); }
};

namespace detail {

/// A recursive-descent parser for one document in the subset of XML that the file comment describes.
///
/// It refers to the text it was given and must not outlive it. It stops at the first error. `read` may be called only
/// once. Each level of nesting in the document uses some of the call stack.
class XmlReader {
public:
    /// Creates a parser for `text`. It keeps a reference to `text`, which must outlive it.
    explicit XmlReader(const std::string& text) : s_(text) {}

    /// Parses the document. The result does not refer to the text.
    Xml read() {
        Xml out;
        if (!checkCharacters()) {
            out.error = error_;
            return out;
        }
        skipSpace();
        if (s_.compare(at_, 5, "<?xml") == 0) {
            const std::size_t end = s_.find("?>", at_);
            if (end == std::string::npos) {
                out.error = "unterminated XML declaration";
                return out;
            }
            at_ = end + 2;
        }
        skipSpace();
        if (!element(out.root)) {
            out.error = error_;
            return out;
        }
        skipSpace();
        if (at_ != s_.size()) {
            out.error = "content after the root element at byte " + std::to_string(at_);
        }
        return out;
    }

private:
    // `checkCharacters`, `name`, `reference`, `attributeValue` and `element` return false after recording an error, and
    // the parse then ends.

    /// Records `what`, with the read position, as the error unless there is one already. Returns false, so that a
    /// caller can return the result. The position can be past the fault.
    bool fail(const std::string& what) {
        if (error_.empty()) {
            error_ = what + " at byte " + std::to_string(at_);
        }
        return false;
    }

    /// Checks the whole text for control characters below U+0020 other than tab, line feed and carriage return, and for
    /// bytes that do not have the shape of UTF-8. The file comment lists the invalid UTF-8 that passes.
    bool checkCharacters() {
        for (std::size_t i = 0; i < s_.size();) {
            const auto c = static_cast<unsigned char>(s_[i]);
            int extra = 0;
            if (c < 0x80) {
                if (c < 0x20 && c != '\t' && c != '\n' && c != '\r') {
                    at_ = i;
                    return fail("a control character U+00" + std::string(c < 0x10 ? "0" : "") + hex(c) +
                                " (not allowed in XML 1.0)");
                }
            } else if ((c & 0xE0) == 0xC0 && c >= 0xC2) {
                extra = 1;
            } else if ((c & 0xF0) == 0xE0) {
                extra = 2;
            } else if ((c & 0xF8) == 0xF0 && c <= 0xF4) {
                extra = 3;
            } else {
                at_ = i;
                return fail("invalid UTF-8");
            }
            for (int k = 1; k <= extra; ++k) {
                if (i + k >= s_.size() || (static_cast<unsigned char>(s_[i + k]) & 0xC0) != 0x80) {
                    at_ = i;
                    return fail("invalid UTF-8");
                }
            }
            i += 1 + extra;
        }
        return true;
    }

    /// Returns `v` in upper-case hexadecimal, without leading zeros.
    static std::string hex(unsigned v) {
        const char* digits = "0123456789ABCDEF";
        std::string out;
        do {
            out.insert(out.begin(), digits[v % 16]);
            v /= 16;
        } while (v);
        return out;
    }

    /// Moves the read position past any XML whitespace.
    void skipSpace() {
        while (at_ < s_.size() && (s_[at_] == ' ' || s_[at_] == '\t' || s_[at_] == '\n' || s_[at_] == '\r')) {
            ++at_;
        }
    }

    /// Returns whether `c` is accepted in a name: an ASCII letter or digit, `-`, `_`, `.`, `:`, or any byte of a
    /// non-ASCII character. XML allows only some non-ASCII characters.
    static bool nameChar(char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
               c == '.' || c == ':' || (static_cast<unsigned char>(c) >= 0x80);
    }

    /// Reads the name of an element or attribute into `out`. A name must not be empty or start with a digit, `-` or
    /// `.`. On failure `out` is unchanged.
    bool name(std::string& out) {
        const std::size_t from = at_;
        while (at_ < s_.size() && nameChar(s_[at_])) {
            ++at_;
        }
        if (at_ == from || (s_[from] >= '0' && s_[from] <= '9') || s_[from] == '-' || s_[from] == '.') {
            return fail("expected a name");
        }
        out = s_.substr(from, at_ - from);
        return true;
    }

    /// Appends code point `cp`, which must be at most U+10FFFF, to `out` as UTF-8.
    static void appendUtf8(std::string& out, uint32_t cp) {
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

    /// Reads the entity or character reference whose `&` is at the read position, and appends the character it stands
    /// for to `out`.
    ///
    /// An `&` with no `;` after it, or with more than 10 bytes before the `;`, is reported as a bare `&`.
    bool reference(std::string& out) {
        ++at_;
        const std::size_t semi = s_.find(';', at_);
        if (semi == std::string::npos || semi - at_ > 10) {
            return fail("a bare '&'");
        }
        const std::string ref = s_.substr(at_, semi - at_);
        at_ = semi + 1;
        if (ref == "amp") {
            out += '&';
        } else if (ref == "lt") {
            out += '<';
        } else if (ref == "gt") {
            out += '>';
        } else if (ref == "quot") {
            out += '"';
        } else if (ref == "apos") {
            out += '\'';
        } else if (ref.size() > 1 && ref[0] == '#') {
            const bool isHex = ref[1] == 'x';
            const std::string digits = ref.substr(isHex ? 2 : 1);
            if (digits.empty() || digits.find_first_not_of(isHex ? "0123456789abcdefABCDEF" : "0123456789") !=
                                      std::string::npos) {
                return fail("a bad character reference &" + ref + ";");
            }
            const unsigned long cp = std::stoul(digits, nullptr, isHex ? 16 : 10);
            if (cp > 0x10FFFF || (cp < 0x20 && cp != 9 && cp != 10 && cp != 13) || (cp >= 0xD800 && cp <= 0xDFFF)) {
                return fail("a reference to a character XML does not allow &" + ref + ";");
            }
            appendUtf8(out, static_cast<uint32_t>(cp));
        } else {
            return fail("an unknown entity &" + ref + ";");
        }
        return true;
    }

    /// Reads a value in single or double quotes and appends it to `out`, with references decoded. A line break
    /// or tab that is in the text itself, not written as a reference, is kept, although XML has a parser turn it into a
    /// space.
    bool attributeValue(std::string& out) {
        if (at_ >= s_.size() || (s_[at_] != '"' && s_[at_] != '\'')) {
            return fail("an attribute value without quotes");
        }
        const char quote = s_[at_++];
        while (true) {
            if (at_ >= s_.size()) {
                return fail("an unterminated attribute value");
            }
            const char c = s_[at_];
            if (c == quote) {
                ++at_;
                return true;
            }
            if (c == '<') {
                return fail("a '<' in an attribute value");
            }
            if (c == '&') {
                if (!reference(out)) {
                    return false;
                }
                continue;
            }
            out += c;
            ++at_;
        }
    }

    /// Reads the element that starts at the read position, with everything inside it, into `e`, which must be empty.
    /// Comments inside it are skipped. On failure `e` holds what was read before the error.
    bool element(XmlElement& e) {
        if (at_ >= s_.size() || s_[at_] != '<') {
            return fail("expected '<'");
        }
        ++at_;
        if (!name(e.name)) {
            return false;
        }
        while (true) {
            const std::size_t before = at_;
            skipSpace();
            if (at_ >= s_.size()) {
                return fail("an unterminated start tag <" + e.name);
            }
            if (s_.compare(at_, 2, "/>") == 0) {
                at_ += 2;
                return true;
            }
            if (s_[at_] == '>') {
                ++at_;
                break;
            }
            if (at_ == before) {
                return fail("no space before an attribute of <" + e.name);
            }
            std::string key;
            if (!name(key)) {
                return false;
            }
            skipSpace();
            if (at_ >= s_.size() || s_[at_] != '=') {
                return fail("an attribute " + key + " without '='");
            }
            ++at_;
            skipSpace();
            std::string value;
            if (!attributeValue(value)) {
                return false;
            }
            if (e.attribute(key)) {
                return fail("a duplicate attribute " + key);
            }
            e.attributes.emplace_back(key, value);
        }
        // The start tag has ended. The rest is the content, up to the end tag.
        while (true) {
            if (at_ >= s_.size()) {
                return fail("an unclosed <" + e.name + ">");
            }
            const char c = s_[at_];
            if (c == '<') {
                if (s_.compare(at_, 2, "</") == 0) {
                    at_ += 2;
                    std::string closing;
                    if (!name(closing)) {
                        return false;
                    }
                    if (closing != e.name) {
                        return fail("</" + closing + "> closes <" + e.name + ">");
                    }
                    skipSpace();
                    if (at_ >= s_.size() || s_[at_] != '>') {
                        return fail("an unterminated end tag");
                    }
                    ++at_;
                    return true;
                }
                if (s_.compare(at_, 4, "<!--") == 0) {
                    const std::size_t end = s_.find("-->", at_);
                    if (end == std::string::npos) {
                        return fail("an unterminated comment");
                    }
                    at_ = end + 3;
                    continue;
                }
                e.children.emplace_back();
                if (!element(e.children.back())) {
                    return false;
                }
                continue;
            }
            if (c == '&') {
                if (!reference(e.text)) {
                    return false;
                }
                continue;
            }
            e.text += c;
            ++at_;
        }
    }

    const std::string& s_;  ///< The document. It belongs to the caller and must outlive this object.
    std::size_t at_ = 0;    ///< The read position, a byte offset into `s_`.
    std::string error_;     ///< The first error `fail` was given, or empty. `read` reports some errors without it.
};

} // namespace detail

/// Parses `text` as a document in the subset of XML that the file comment describes. An error gives the byte offset at
/// which reading stopped, except for an XML declaration that does not end. The result does not refer to `text`.
inline Xml readXml(const std::string& text) { return detail::XmlReader(text).read(); }

// ========== Console ==========

/// Returns the first number that follows `word` and a colon on the same line of `text`, or -1 if there is none. If
/// there are several matches, the last one counts.
///
/// The match ignores case and may begin anywhere in a line, even inside a longer word. `word` is used as part of a
/// regular expression, so it must not contain characters that are special there. Colours must be removed with
/// `stripAnsi` first, because the digits of an escape sequence between the colon and the number would be taken for the
/// number. A number too large for `long long` throws `std::out_of_range`.
inline long long consoleCount(const std::string& text, const std::string& word) {
    const std::regex re(word + ":[^0-9\\n]*([0-9]+)", std::regex::icase);
    long long n = -1;
    for (auto it = std::sregex_iterator(text.begin(), text.end(), re); it != std::sregex_iterator(); ++it) {
        n = std::stoll((*it)[1].str());
    }
    return n;
}

/// Returns `text` without the ANSI escape sequences made of `ESC [`, any digits and semicolons, and `m`, which set
/// colours and text styles. Any other escape sequence is kept.
inline std::string stripAnsi(const std::string& text) {
    return std::regex_replace(text, std::regex("\x1b\\[[0-9;]*m"), "");
}

} // namespace Elm::EcoTest::ReportCheck

#endif // ECO_TEST_UNIT_REPORT_CHECK_H
