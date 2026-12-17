//===- ReportCheck.hpp - Readers of eco-test's reports for the unit tests -----===//
//
// The unit tests check reports for facts, not bytes: elm-test-rs is the reference for each test's outcome and for
// what the machine-readable formats contain, and eco-test may change its console layout and wording. This header
// reads the reports back:
//
//   - `readNdjson`: the json report, one JsonTape document per line (every line must parse);
//   - `readXml`: the junit report, parsed as XML by a small well-formedness checker for the subset JUnit uses (a
//     prolog, elements, attributes, character data, the five predefined entities and character references); it
//     rejects what an XML parser rejects there: `<` or a bare `&` in an attribute value or text, an unterminated
//     quote, mismatched tags, a duplicate attribute, characters XML 1.0 forbids, invalid UTF-8;
//   - `readJson`: the exercism report, one JSON document;
//   - `consoleCount`: a total of the console summary ("Passed", "Failed", "Todo"), whatever surrounds it.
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

/**
 * A parsed JSON document, or the reason it did not parse.
 */
struct Json {
    Document doc;
    std::string error;  // Empty when the text parsed.
    bool ok() const { return error.empty() && !doc.nodes.empty(); }
};

// Parses `text` as one JSON document.
inline Json readJson(const std::string& text) {
    Json j;
    if (!j.doc.parse(text.data(), text.size(), j.error) && j.error.empty()) {
        j.error = "does not parse";
    }
    return j;
}

/**
 * The lines of an NDJSON report, each parsed.
 */
struct Ndjson {
    std::vector<std::shared_ptr<Json>> lines;
    std::vector<std::string> errors;  // "line N: reason" for each line that does not parse.
};

// Parses every non-empty line of `text`; the report must end with a newline (each event is a line).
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

// The member `name` of object node `obj`, or nullptr.
inline const Node* member(const Document& d, const Node& obj, const std::string& name) {
    if (obj.type != Type::Object) {
        return nullptr;
    }
    const uint32_t i = d.member(obj, name);
    return i == kNone ? nullptr : &d.at(i);
}

// The string member `name`, or nullopt when it is missing or not a string.
inline std::optional<std::string> stringMember(const Document& d, const Node& obj, const std::string& name) {
    const Node* n = member(d, obj, name);
    if (!n || n->type != Type::String) {
        return std::nullopt;
    }
    return n->text;
}

// The elements of array node `arr`.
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

// The strings of array member `name` (non-strings left out), or nullopt when it is not an array.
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

// Joins `labels` with " / ", for messages and map keys.
inline std::string joinLabels(const std::vector<std::string>& labels) {
    std::string s;
    for (std::size_t i = 0; i < labels.size(); ++i) {
        s += (i ? " / " : "") + labels[i];
    }
    return s;
}

// ========== XML ==========

/**
 * One XML element: its name, its attributes (values decoded), its children and its character data.
 */
struct XmlElement {
    std::string name;
    std::vector<std::pair<std::string, std::string>> attributes;
    std::vector<XmlElement> children;
    std::string text;

    // The value of attribute `key`, or nullopt.
    std::optional<std::string> attribute(const std::string& key) const {
        for (const auto& [k, v] : attributes) {
            if (k == key) {
                return v;
            }
        }
        return std::nullopt;
    }

    // The children named `childName`.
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

/**
 * A parsed XML document: its root element, or the first well-formedness error.
 */
struct Xml {
    XmlElement root;
    std::string error;  // Empty when the document is well-formed.
    bool ok() const { return error.empty(); }
};

namespace detail {

/**
 * A recursive-descent reader of one XML document; records the first error and stops there.
 */
class XmlReader {
public:
    // Reads `text`, which must outlive the reader.
    explicit XmlReader(const std::string& text) : s_(text) {}

    // Parses the document.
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
    bool fail(const std::string& what) {
        if (error_.empty()) {
            error_ = what + " at byte " + std::to_string(at_);
        }
        return false;
    }

    // Valid UTF-8, and no character XML 1.0 forbids (controls other than tab, LF and CR).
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

    static std::string hex(unsigned v) {
        const char* digits = "0123456789ABCDEF";
        std::string out;
        do {
            out.insert(out.begin(), digits[v % 16]);
            v /= 16;
        } while (v);
        return out;
    }

    void skipSpace() {
        while (at_ < s_.size() && (s_[at_] == ' ' || s_[at_] == '\t' || s_[at_] == '\n' || s_[at_] == '\r')) {
            ++at_;
        }
    }

    static bool nameChar(char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
               c == '.' || c == ':' || (static_cast<unsigned char>(c) >= 0x80);
    }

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

    // Appends the UTF-8 of code point `cp`.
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

    // A reference after '&', decoded into `out`.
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
        // Content.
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

    const std::string& s_;  // The document.
    std::size_t at_ = 0;    // The read position.
    std::string error_;     // The first error, "" while there is none.
};

} // namespace detail

// Parses `text` as an XML document (the subset described above).
inline Xml readXml(const std::string& text) { return detail::XmlReader(text).read(); }

// ========== Console ==========

// The number after "<word>:" in the console summary (the last such line, case ignored), or -1.
inline long long consoleCount(const std::string& text, const std::string& word) {
    const std::regex re(word + ":[^0-9\\n]*([0-9]+)", std::regex::icase);
    long long n = -1;
    for (auto it = std::sregex_iterator(text.begin(), text.end(), re); it != std::sregex_iterator(); ++it) {
        n = std::stoll((*it)[1].str());
    }
    return n;
}

// Removes ANSI escape sequences.
inline std::string stripAnsi(const std::string& text) {
    return std::regex_replace(text, std::regex("\x1b\\[[0-9;]*m"), "");
}

} // namespace Elm::EcoTest::ReportCheck

#endif // ECO_TEST_UNIT_REPORT_CHECK_H
