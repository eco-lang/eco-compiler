//===- Report.cpp - The reporters' shared helpers and factory ---------------===//
//
// This file also defines those member functions of `Spool` that ReportFactories.hpp declares without a body.
//
//===----------------------------------------------------------------------===//

#include "Report.hpp"

#include "ReportFactories.hpp"
#include "WorkerIo.hpp"

#include <charconv>
#include <cmath>
#include <cstdlib>

namespace Elm::EcoTest {

// ========== OutputSink ==========

namespace {

/// The most bytes an `OutputSink` holds back. A longer text is written without being copied.
constexpr std::size_t kSinkBuffer = 1024 * 1024;

} // namespace

void OutputSink::write(std::string_view text) {
    if (failed_) {
        return;
    }
    if (buffer_.size() + text.size() > kSinkBuffer) {
        flush();
        if (text.size() >= kSinkBuffer) {
            if (!writeAll(fd_, text)) {
                failed_ = true;
            }
            return;
        }
    }
    buffer_.append(text);
}

void OutputSink::flush() {
    if (!buffer_.empty() && !failed_ && !writeAll(fd_, buffer_)) {
        failed_ = true;
    }
    buffer_.clear();
}

// ========== Text helpers ==========

std::string jsNumberToString(double value) {
    if (std::isnan(value)) {
        return "NaN";
    }
    if (std::isinf(value)) {
        return value > 0 ? "Infinity" : "-Infinity";
    }
    if (value == 0) {
        return "0";  // Also for -0.
    }
    std::string sign;
    if (value < 0) {
        sign = "-";
        value = -value;
    }
    // Without a precision, `to_chars` gives the shortest digits that read back, here as "d[.ddd]e(+|-)XX".
    char buf[64];
    const auto res = std::to_chars(buf, buf + sizeof buf, value, std::chars_format::scientific);
    const std::string_view sci(buf, static_cast<std::size_t>(res.ptr - buf));
    const std::size_t e = sci.find('e');
    std::string digits;
    for (char c : sci.substr(0, e)) {
        if (c != '.') {
            digits.push_back(c);
        }
    }
    const int exponent = std::atoi(std::string(sci.substr(e + 1)).c_str());
    // With digits d1 to dk, the value is 0.d1d2...dk x 10^n. The cases below, and their limits 21 and -6, are
    // JavaScript's.
    const int k = static_cast<int>(digits.size());
    const int n = exponent + 1;
    std::string out = sign;
    if (k <= n && n <= 21) {
        out += digits;
        out.append(static_cast<std::size_t>(n - k), '0');
    } else if (0 < n && n <= 21) {
        out += digits.substr(0, static_cast<std::size_t>(n));
        out += '.';
        out += digits.substr(static_cast<std::size_t>(n));
    } else if (-6 < n && n <= 0) {
        out += "0.";
        out.append(static_cast<std::size_t>(-n), '0');
        out += digits;
    } else {
        out += digits[0];
        if (k > 1) {
            out += '.';
            out += digits.substr(1);
        }
        out += 'e';
        out += n - 1 >= 0 ? '+' : '-';
        out += std::to_string(std::abs(n - 1));
    }
    return out;
}

std::string indentLines(std::string_view text) {
    std::string out = "    ";
    for (char c : text) {
        out.push_back(c);
        if (c == '\n') {
            out += "    ";
        }
    }
    return out;
}

std::string debugToStringString(std::string_view text) {
    std::string out = "\"";
    for (char c : text) {
        switch (c) {
            case '\\':
                out += "\\\\";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\t':
                out += "\\t";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\v':
                out += "\\v";
                break;
            case '\0':
                out += "\\0";
                break;
            case '"':
                out += "\\\"";
                break;
            default:
                out.push_back(c);
                break;
        }
    }
    out += "\"";
    return out;
}

std::string xmlAttributeValue(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (char c : text) {
        switch (c) {
            case '&':
                out += "&amp;";
                break;
            case '<':
                out += "&lt;";
                break;
            case '>':
                out += "&gt;";
                break;
            case '"':
                out += "&quot;";
                break;
            case '\'':
                out += "&apos;";
                break;
            case '\n':
                out += "&#10;";
                break;
            case '\r':
                out += "&#13;";
                break;
            case '\t':
                out += "&#9;";
                break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    out += "\xEF\xBF\xBD";  // U+FFFD
                } else {
                    out.push_back(c);
                }
                break;
        }
    }
    return out;
}

std::string consoleFailureLabels(const std::vector<std::string>& labels, bool color) {
    std::vector<const std::string*> kept;
    for (const std::string& l : labels) {
        if (!l.empty()) {
            kept.push_back(&l);
        }
    }
    if (kept.empty()) {
        return "";
    }
    std::string out;
    for (std::size_t i = kept.size(); i-- > 1;) {
        if (color) {
            out += Ansi::kDarkOn;
        }
        out += "↓ " + *kept[i] + "\n";
        if (color) {
            out += Ansi::kDarkOff;
        }
    }
    if (color) {
        out += Ansi::kRed;
    }
    out += "✗ " + *kept[0] + "\n";
    if (color) {
        out += Ansi::kColorOff;
    }
    return out;
}

std::vector<std::string> splitLogLines(std::string_view captured) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (start < captured.size()) {
        const std::size_t nl = captured.find('\n', start);
        if (nl == std::string_view::npos) {
            out.emplace_back(captured.substr(start));
            break;
        }
        out.emplace_back(captured.substr(start, nl + 1 - start));
        start = nl + 1;
    }
    return out;
}

std::optional<long long> elmStringToInt(std::string_view text) {
    std::size_t i = 0;
    bool negative = false;
    if (!text.empty() && (text[0] == '+' || text[0] == '-')) {
        negative = text[0] == '-';
        i = 1;
    }
    if (i >= text.size()) {
        return std::nullopt;
    }
    long long value = 0;
    for (; i < text.size(); ++i) {
        const char c = text[i];
        if (c < '0' || c > '9') {
            return std::nullopt;
        }
        if (value > (1LL << 53)) {
            return std::nullopt;  // Stops well before `value` could overflow.
        }
        value = value * 10 + (c - '0');
    }
    return negative ? -value : value;
}

namespace {

/// A reader that gives the UTF-16 code units of a UTF-8 string one after another.
///
/// It refers to the string's bytes, which must stay valid while it is used. A surrogate encoded on its own comes out as
/// that code unit. Other malformed input gives unspecified units, but nothing is read past the end of the string.
class Utf16Units {
public:
    /// Creates a reader at the start of `s`.
    explicit Utf16Units(std::string_view s) : s_(s) {}

    /// Returns the next code unit, or -1 at the end, however often it is called there.
    int next() {
        if (pendingLow_ >= 0) {
            const int u = pendingLow_;
            pendingLow_ = -1;
            return u;
        }
        if (at_ >= s_.size()) {
            return -1;
        }
        const auto b0 = static_cast<unsigned char>(s_[at_]);
        uint32_t cp;
        std::size_t len;
        if (b0 < 0x80) {
            cp = b0;
            len = 1;
        } else if ((b0 & 0xE0) == 0xC0) {
            cp = b0 & 0x1Fu;
            len = 2;
        } else if ((b0 & 0xF0) == 0xE0) {
            cp = b0 & 0x0Fu;
            len = 3;
        } else {
            cp = b0 & 0x07u;
            len = 4;
        }
        if (at_ + len > s_.size()) {
            len = s_.size() - at_;
        }
        for (std::size_t i = 1; i < len; ++i) {
            cp = (cp << 6) | (static_cast<unsigned char>(s_[at_ + i]) & 0x3Fu);
        }
        at_ += len;
        if (cp >= 0x10000) {
            const uint32_t v = cp - 0x10000;
            pendingLow_ = static_cast<int>(0xDC00 + (v & 0x3FF));
            return static_cast<int>(0xD800 + (v >> 10));
        }
        return static_cast<int>(cp);
    }

private:
    std::string_view s_;
    std::size_t at_ = 0;
    int pendingLow_ = -1;  ///< The second half of a surrogate pair whose first half was just returned, or -1.
};

} // namespace

int compareUtf16(std::string_view a, std::string_view b) {
    Utf16Units ua(a);
    Utf16Units ub(b);
    for (;;) {
        const int x = ua.next();
        const int y = ub.next();
        if (x != y) {
            return x < y ? -1 : 1;  // A string that ends first gives -1, so it comes first.
        }
        if (x < 0) {
            return 0;
        }
    }
}

// ========== Spool ==========

Spool::~Spool() {
    if (file_) {
        std::fclose(file_);
    }
}

void Spool::append(std::string_view text) {
    if (failed_ || text.empty()) {
        return;
    }
    if (!file_) {
        file_ = std::fopen(path_.string().c_str(), "wb");
        if (!file_) {
            failed_ = true;
            return;
        }
    }
    if (std::fwrite(text.data(), 1, text.size(), file_) != text.size()) {
        failed_ = true;
    }
    bytes_ += text.size();
}

bool Spool::copyTo(OutputSink& out, std::string& error) {
    if (file_) {
        if (std::fclose(file_) != 0) {
            failed_ = true;
        }
        file_ = nullptr;
    }
    if (failed_) {
        error = "cannot write " + path_.string();
        return false;
    }
    if (bytes_ == 0) {
        return true;
    }
    std::FILE* in = std::fopen(path_.string().c_str(), "rb");
    if (!in) {
        error = "cannot read " + path_.string();
        return false;
    }
    std::string block(1024 * 1024, '\0');
    for (;;) {
        const std::size_t n = std::fread(block.data(), 1, block.size(), in);
        if (n == 0) {
            break;
        }
        out.write(std::string_view(block.data(), n));
    }
    std::fclose(in);
    return true;
}

// ========== Factory ==========

std::unique_ptr<Reporter> makeReporter(const RunInfo& info, OutputSink& out) {
    switch (info.report) {
        case RunConfig::Report::ConsoleColor:
            return makeConsoleReporter(out, true);
        case RunConfig::Report::ConsoleNoColor:
            return makeConsoleReporter(out, false);
        case RunConfig::Report::ConsoleDebug:
            return makeConsoleDebugReporter(out);
        case RunConfig::Report::Json:
            return makeJsonReporter(out);
        case RunConfig::Report::Junit:
            return makeJunitReporter(out);
        case RunConfig::Report::Exercism:
            return makeExercismReporter(out);
    }
    return makeConsoleReporter(out, false);
}

} // namespace Elm::EcoTest
