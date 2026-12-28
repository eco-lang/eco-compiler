// Many of this repository's tests are a source file that says, in its own comments, what running or compiling it must
// print. The C++ harnesses that run such tests share this reader, so that a directive which several of them use is
// parsed the same way by each. JavaScript runners under test/scripts (run-js-e2e.js, run-elm-e2e.js, run-jvm-e2e.js,
// run-jvm-fixtures.js) have ports of parts of it, which must be kept in step.
//
// A *directive* is a comment line that a harness acts on. There are two families:
//
//   - CHECK directives say what the output must contain. This file parses them and matches them against an output.
//   - Process directives, further down, say how to compile or run the test and what else to expect. This file only
//     reads them; the harnesses apply them.
//
// A directive that is silently skipped leaves a test that passes while it checks nothing. An unrecognised CHECK
// variant is therefore an error, and so are most malformed process directives.
//
// The CHECK directives follow LLVM's FileCheck, with differences given below. They are written here with the prefix
// `// CHECK:`. A caller may pass another, such as `-- CHECK:` for Elm, and the variants are derived from it. A
// directive may stand anywhere on a line, and only one on a line counts.
//
//   CHECK:       the pattern must match.
//   CHECK-NOT:   the pattern must match nowhere in the output. FileCheck looks only between the matches around it.
//   CHECK-DAG:   consecutive CHECK-DAGs match in any order, without overlapping one another.
//   CHECK-LABEL: divides the output into blocks. The labels are matched first, in order, and the directives between
//                two labels must match between the matches of those labels.
//   CHECK-SAME:  must match on the line where the constraint before it matched, at or after the end of that match.
//   CHECK-NEXT:  must match on the line after the one where the constraint before it matched.
//
// CHECK-SAME and CHECK-NEXT are *continuations*: they attach to the nearest *positive* directive (any but CHECK-NOT)
// before them, whose own pattern is then the *base pattern* of a group. With no positive directive to attach to, at the
// start of the file or after a CHECK-NOT, a continuation counts as a plain CHECK.
//
// What the written order of the directives means depends on `CheckOrder`. `Ordered`, the default, is FileCheck's
// meaning and the one described above. In `Unordered`, a positive pattern only has to appear somewhere, so CHECK-DAG
// and CHECK-LABEL are plain CHECKs; the Elm end-to-end hosts pass it, because their fixtures were not written with the
// order in mind. The two also differ in how a group is matched:
//
//   - `Ordered` takes the first match of the base pattern in the text allowed, and fails if a continuation does not
//     follow it. A CHECK-DAG whose group overlaps that of an earlier one in the same series is then looked for further
//     on.
//   - `Unordered` tries each match of the base pattern in turn. For each it takes the first match of a continuation.
//
// A pattern is literal text, except that `{{...}}` holds an ECMAScript regular expression, which ends at the first
// `}}`. Its text is inserted as it is, with no group around it, so an alternation `a{{b|c}}d` means `ab` or `cd`;
// write `a{{(b|c)}}d`. If the resulting expression is malformed, the whole pattern, braces included, is searched for as
// literal text. A CHECK then usually fails, but a CHECK-NOT usually passes, and hides the mistake.

#pragma once

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace eco_test {

/// One positive directive with its continuations, or one CHECK-NOT.
///
/// `extractCheckPatterns` never gives a negated pattern continuations, and `verifyPatterns` ignores any it finds there.
struct CheckPattern {
    /// A CHECK-SAME or CHECK-NEXT attached to the pattern.
    struct Continuation {
        /// Where the continuation must match, relative to the match of the constraint before it.
        enum class Kind { SameLine, NextLine };
        Kind kind;
        std::string pattern;
    };

    /// The directive a positive pattern came from. Only `CheckOrder::Ordered` uses it. The parser gives `Check` to a
    /// CHECK-NOT and to a CHECK-SAME or CHECK-NEXT that had nothing to attach to.
    enum class Kind { Check, Dag, Label };

    std::string pattern;
    bool negated;  ///< Whether this is a CHECK-NOT.
    std::vector<Continuation> continuations;
    Kind kind = Kind::Check;
};

/// How `verifyPatterns` treats the written order of positive directives. CHECK-NOT is unaffected: its pattern must be
/// absent from the whole output under either value.
///
/// Under `Ordered`, each directive must match at or after the end of the match before it, CHECK-DAG and CHECK-LABEL
/// have their FileCheck meaning, and a regular expression never matches across lines.
///
/// Under `Unordered`, each positive pattern only has to appear somewhere. A CHECK-NOT, or a positive pattern without
/// continuations, is searched for in the output as a whole, so its regular expression can match across lines.
enum class CheckOrder { Ordered, Unordered };

/// Returns `pattern` without its leading spaces and tabs and its trailing spaces, tabs, carriage returns and newlines.
/// Text with nothing else in it is not emptied: some of those characters remain.
inline std::string trimCheckPattern(std::string pattern) {
    size_t start = pattern.find_first_not_of(" \t");
    if (start != std::string::npos) {
        pattern = pattern.substr(start);
    }
    size_t end = pattern.find_last_not_of(" \t\r\n");
    if (end != std::string::npos) {
        pattern = pattern.substr(0, end + 1);
    }
    return pattern;
}

namespace detail {

/// Returns the prefix of the directive variant `word`, made by putting `-word` before the colon that ends
/// `checkPrefix`: `// CHECK:` and `DAG` give `// CHECK-DAG:`. A prefix without a final colon gets `-word:` appended.
inline std::string variantPrefix(const char* checkPrefix, const char* word) {
    std::string base(checkPrefix);
    if (!base.empty() && base.back() == ':') {
        base.pop_back();
    }
    base.push_back('-');
    base.append(word);
    base.push_back(':');
    return base;
}

/// Returns the regular expression that `pattern` stands for: the text outside `{{...}}` escaped, and the text inside
/// as it is. From a `{{` that is never closed, the rest is literal. Returns `std::nullopt` for a pattern with no `{{`,
/// which can be searched for as plain text. The result is not checked for being well formed.
inline std::optional<std::string> buildCheckRegexStr(const std::string& pattern) {
    if (pattern.find("{{") == std::string::npos) {
        return std::nullopt;
    }
    static constexpr const char kRegexSpecials[] = R"(.^$|?*+()[]{}\)";
    std::string re;
    re.reserve(pattern.size() * 2);
    size_t pos = 0;
    auto appendLiteral = [&](size_t end) {
        for (size_t i = pos; i < end; ++i) {
            char c = pattern[i];
            if (std::strchr(kRegexSpecials, c)) re.push_back('\\');
            re.push_back(c);
        }
    };
    while (pos < pattern.size()) {
        size_t open = pattern.find("{{", pos);
        if (open == std::string::npos) {
            appendLiteral(pattern.size());
            break;
        }
        appendLiteral(open);
        size_t close = pattern.find("}}", open + 2);
        if (close == std::string::npos) {
            // Never closed: the rest, braces included, is literal.
            pos = open;
            appendLiteral(pattern.size());
            break;
        }
        re.append(pattern, open + 2, close - open - 2);
        pos = close + 2;
    }
    return re;
}

/// Returns the begin and end offsets in `text` of the first match of `pattern` at or after `from`, or `std::nullopt` if
/// there is none. A regular expression sees only the text from `from` on, so `^` matches at `from`. A malformed one
/// makes the whole pattern literal text.
inline std::optional<std::pair<size_t, size_t>> findPatternIn(
        const std::string& text, size_t from, const std::string& pattern) {
    if (from > text.size()) {
        return std::nullopt;
    }
    auto substrFind = [&]() -> std::optional<std::pair<size_t, size_t>> {
        size_t p = text.find(pattern, from);
        if (p == std::string::npos) return std::nullopt;
        return std::make_pair(p, p + pattern.size());
    };
    auto reStr = buildCheckRegexStr(pattern);
    if (!reStr) {
        return substrFind();
    }
    try {
        std::regex re(*reStr);
        std::smatch m;
        std::string tail = text.substr(from);
        if (!std::regex_search(tail, m, re)) return std::nullopt;
        return std::make_pair(from + m.position(0),
                              from + m.position(0) + m.length(0));
    } catch (const std::regex_error&) {
        return substrFind();
    }
}

}  // namespace detail

namespace detail {

/// The prefixes of one directive family: the CHECK prefix, the CHECK-NOT prefix, and those of the variants derived from
/// the CHECK prefix.
struct PrefixFamily {
    // `bareBase` is the CHECK prefix without its colon, as in `// CHECK`. It finds variants not among the others.
    std::string check, notP, dag, same, next, label, bareBase;

    /// Derives the variants from `checkPrefix`. `checkNotPrefix` is taken as given.
    PrefixFamily(const char* checkPrefix, const char* checkNotPrefix)
        : check(checkPrefix), notP(checkNotPrefix),
          dag(variantPrefix(checkPrefix, "DAG")),
          same(variantPrefix(checkPrefix, "SAME")),
          next(variantPrefix(checkPrefix, "NEXT")),
          label(variantPrefix(checkPrefix, "LABEL")),
          bareBase(checkPrefix) {
        if (!bareBase.empty() && bareBase.back() == ':') bareBase.pop_back();
    }
};

/// Returns the CHECK directives of every family in `families`, in the order of the lines of `content`.
///
/// A line belongs to the first family with a directive on it. A directive with nothing after its prefix is skipped.
/// Throws `std::runtime_error` for a line that holds no known directive of any family but does hold an unknown variant
/// of one, such as `// CHECK-COUNT-3:`. With a space or tab before the colon the text is taken for prose and ignored.
/// So are the variant `MODE` and any whose name starts with `MLIR`, which are directives read separately.
inline std::vector<CheckPattern> extractCheckPatternsImpl(
        const std::string& content, const std::vector<PrefixFamily>& families) {
    enum class D { None, Not, Same, Next, Dag, Label, Check };

    std::vector<CheckPattern> patterns;
    // The index in `patterns` of the positive directive that a continuation attaches to, or -1 if there is none.
    int lastPositive = -1;

    auto grab = [](const std::string& line, size_t pos, size_t prefixLen) {
        return trimCheckPattern(line.substr(pos + prefixLen));
    };

    std::istringstream stream(content);
    std::string line;
    while (std::getline(stream, line)) {
        D d = D::None;
        std::string p;
        std::string unknown;  // the first unknown variant on this line, as `<prefix>-WORD:`
        for (const PrefixFamily& f : families) {
            size_t pos;
            if ((pos = line.find(f.notP)) != std::string::npos) {
                d = D::Not; p = grab(line, pos, f.notP.size());
            } else if ((pos = line.find(f.same)) != std::string::npos) {
                d = D::Same; p = grab(line, pos, f.same.size());
            } else if ((pos = line.find(f.next)) != std::string::npos) {
                d = D::Next; p = grab(line, pos, f.next.size());
            } else if ((pos = line.find(f.dag)) != std::string::npos) {
                d = D::Dag; p = grab(line, pos, f.dag.size());
            } else if ((pos = line.find(f.label)) != std::string::npos) {
                d = D::Label; p = grab(line, pos, f.label.size());
            } else if ((pos = line.find(f.check)) != std::string::npos) {
                d = D::Check; p = grab(line, pos, f.check.size());
            } else if ((pos = line.find(f.bareBase + "-")) != std::string::npos &&
                       unknown.empty()) {
                // A colon straight after the variant's name marks a directive; without it this is prose. MLIR names a
                // family of its own, which the caller reads in a second pass with its own prefix, and CHECK-MODE is a
                // process directive.
                size_t colon = line.find(':', pos + f.bareBase.size());
                size_t wordEnd = line.find_first_of(" \t", pos + f.bareBase.size());
                if (colon != std::string::npos &&
                    (wordEnd == std::string::npos || colon < wordEnd)) {
                    size_t wordStart = pos + f.bareBase.size() + 1;
                    std::string word = line.substr(wordStart, colon - wordStart);
                    if (word.rfind("MLIR", 0) != 0 && word != "MODE") {
                        unknown = line.substr(pos, colon - pos + 1);
                    }
                }
            }
            if (d != D::None) break;
        }
        if (d == D::None) {
            if (!unknown.empty()) {
                throw std::runtime_error(
                    "CheckPatterns: unsupported CHECK variant in test file: " + unknown +
                    " (supported: CHECK, CHECK-NOT, CHECK-DAG, CHECK-SAME, "
                    "CHECK-NEXT, CHECK-LABEL)");
            }
            continue;
        }
        if (p.empty()) continue;
        switch (d) {
        case D::Not:
            patterns.push_back({std::move(p), /*negated=*/true, {}});
            lastPositive = -1;
            break;
        case D::Same:
        case D::Next:
            if (lastPositive >= 0) {
                patterns[lastPositive].continuations.push_back(
                    {d == D::Same ? CheckPattern::Continuation::Kind::SameLine
                                  : CheckPattern::Continuation::Kind::NextLine,
                     std::move(p)});
            } else {
                patterns.push_back({std::move(p), /*negated=*/false, {}});
                lastPositive = static_cast<int>(patterns.size()) - 1;
            }
            break;
        default:
            patterns.push_back({std::move(p), /*negated=*/false, {},
                                d == D::Dag     ? CheckPattern::Kind::Dag
                                : d == D::Label ? CheckPattern::Kind::Label
                                                : CheckPattern::Kind::Check});
            lastPositive = static_cast<int>(patterns.size()) - 1;
            break;
        }
    }
    return patterns;
}

}  // namespace detail

/// Returns the CHECK directives in `content`, in file order, with each continuation attached to its base pattern.
///
/// `checkPrefix` is the prefix of a plain CHECK, colon included, and the prefixes of the other variants are derived
/// from it, except that of CHECK-NOT, which is `checkNotPrefix`. Neither may be null. A directive with nothing after
/// its prefix is skipped, but one followed only by blanks is kept, with blanks as its pattern.
///
/// Throws `std::runtime_error` for a line whose only directive is an unsupported variant of `checkPrefix`, such as
/// `// CHECK-COUNT-3:`. Variants named `MODE`, or with a name that starts with `MLIR`, are ignored instead.
inline std::vector<CheckPattern> extractCheckPatterns(
        const std::string& content,
        const char* checkPrefix = "// CHECK:",
        const char* checkNotPrefix = "// CHECK-NOT:") {
    return detail::extractCheckPatternsImpl(content, {{checkPrefix, checkNotPrefix}});
}

/// Returns the CHECK directives in `content` for the named prefixes, in file order, as FileCheck's `--check-prefixes`
/// does. The names have no comment marker or colon: `{"CHECK", "JIT"}` selects `// CHECK:`, `// JIT-NOT:` and so on.
///
/// A line that holds directives of several prefixes counts for the first of them in `prefixes`. Directives with other
/// prefixes are ignored, and unsupported variants of the named ones are treated as in `extractCheckPatterns`.
inline std::vector<CheckPattern> extractCheckPatternsForPrefixes(
        const std::string& content, const std::vector<std::string>& prefixes) {
    std::vector<detail::PrefixFamily> families;
    for (const std::string& name : prefixes) {
        const std::string check = "// " + name + ":";
        const std::string notP = "// " + name + "-NOT:";
        families.emplace_back(check.c_str(), notP.c_str());
    }
    return detail::extractCheckPatternsImpl(content, families);
}

/// Returns whether `pattern` matches anywhere in `output`. The output is searched as one text, not line by line. A
/// malformed regular expression makes the whole pattern literal text.
inline bool patternMatches(const std::string& output,
                            const std::string& pattern) {
    auto reStr = detail::buildCheckRegexStr(pattern);
    if (!reStr) {
        return output.find(pattern) != std::string::npos;
    }
    try {
        return std::regex_search(output, std::regex(*reStr));
    } catch (const std::regex_error&) {
        return output.find(pattern) != std::string::npos;
    }
}

namespace detail {

/// Returns whether some match of the base pattern of `cp`, on one of `lines`, is followed by all its continuations.
///
/// Each match of the base pattern is tried. From there each continuation takes its first match, on the same line at or
/// after the end of the previous one, or anywhere on the next line; a later match of a continuation is not tried.
inline bool groupMatches(const std::vector<std::string>& lines,
                         const CheckPattern& cp) {
    for (size_t i = 0; i < lines.size(); ++i) {
        size_t searchFrom = 0;
        while (true) {
            auto base = findPatternIn(lines[i], searchFrom, cp.pattern);
            if (!base) break;
            size_t curLine = i;
            size_t curPos = base->second;
            bool ok = true;
            for (const auto& cont : cp.continuations) {
                if (cont.kind == CheckPattern::Continuation::Kind::SameLine) {
                    auto m = findPatternIn(lines[curLine], curPos, cont.pattern);
                    if (!m) { ok = false; break; }
                    curPos = m->second;
                } else {  // NextLine
                    ++curLine;
                    if (curLine >= lines.size()) { ok = false; break; }
                    auto m = findPatternIn(lines[curLine], 0, cont.pattern);
                    if (!m) { ok = false; break; }
                    curPos = m->second;
                }
            }
            if (ok) return true;
            searchFrom = base->first + 1;
        }
    }
    return false;
}

/// Returns the lines of `output` without their line ends, which may be `\n` or `\r\n`.
inline std::vector<std::string> splitLines(const std::string& output) {
    std::vector<std::string> lines;
    std::istringstream stream(output);
    std::string line;
    while (std::getline(stream, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(std::move(line));
    }
    return lines;
}

}  // namespace detail

namespace detail {

/// Returns the begin and end offsets of the first match of `pattern` that lies within `text` from `from` up to `to`, or
/// `std::nullopt` if there is none.
///
/// A regular expression is matched one line at a time, so a match never crosses lines. `^` matches at the start of a
/// line but not at a `from` inside one, and `$` matches at the end of a line or at `to`. A malformed expression makes
/// the whole pattern literal text.
inline std::optional<std::pair<size_t, size_t>> findPatternInRange(
        const std::string& text, size_t from, size_t to, const std::string& pattern) {
    if (to > text.size()) to = text.size();
    if (from > to) return std::nullopt;
    auto substrFind = [&]() -> std::optional<std::pair<size_t, size_t>> {
        size_t p = text.find(pattern, from);
        if (p == std::string::npos || p + pattern.size() > to) return std::nullopt;
        return std::make_pair(p, p + pattern.size());
    };
    auto reStr = buildCheckRegexStr(pattern);
    if (!reStr) {
        return substrFind();
    }
    try {
        std::regex re(*reStr);
        std::smatch m;
        size_t lineBegin = from;
        while (lineBegin > 0 && text[lineBegin - 1] != '\n') --lineBegin;
        for (size_t start = from; start <= to;) {
            size_t nl = text.find('\n', start);
            size_t end = std::min(nl == std::string::npos ? text.size() : nl, to);
            auto flags = start == lineBegin
                ? std::regex_constants::match_default
                : (std::regex_constants::match_prev_avail | std::regex_constants::match_not_bol);
            if (std::regex_search(text.cbegin() + start, text.cbegin() + end, m, re, flags)) {
                size_t b = static_cast<size_t>(m[0].first - text.cbegin());
                return std::make_pair(b, b + static_cast<size_t>(m.length(0)));
            }
            if (nl == std::string::npos || nl >= to) break;
            start = lineBegin = nl + 1;
        }
        return std::nullopt;
    } catch (const std::regex_error&) {
        return substrFind();
    }
}

/// Returns the number, counted from 1, of the line of `text` that holds offset `pos`.
inline size_t lineNumberAt(const std::string& text, size_t pos) {
    size_t n = 1;
    for (size_t i = 0; i < pos && i < text.size(); ++i)
        if (text[i] == '\n') ++n;
    return n;
}

/// Finds the group `cp` within `text` from `from` up to `to`, and returns the offsets where its base pattern's match
/// begins and its last constraint's match ends.
///
/// Only the first match of the base pattern is considered. If a continuation does not follow it, the result is
/// `std::nullopt`, even where a later match of the base pattern would do.
inline std::optional<std::pair<size_t, size_t>> findGroupInRange(
        const std::string& text, size_t from, size_t to, const CheckPattern& cp) {
    // The end of the line that holds `pos`, or `to` if that comes first.
    auto lineEnd = [&](size_t pos) {
        size_t e = text.find('\n', pos);
        return std::min(e == std::string::npos ? text.size() : e, to);
    };
    auto base = findPatternInRange(text, from, to, cp.pattern);
    if (!base) return std::nullopt;
    size_t curEnd = base->second;
    for (const auto& cont : cp.continuations) {
        std::optional<std::pair<size_t, size_t>> m;
        if (cont.kind == CheckPattern::Continuation::Kind::SameLine) {
            m = findPatternInRange(text, curEnd, lineEnd(curEnd), cont.pattern);
        } else {  // NextLine
            size_t nl = text.find('\n', curEnd);
            if (nl != std::string::npos && nl + 1 < to)
                m = findPatternInRange(text, nl + 1, lineEnd(nl + 1), cont.pattern);
        }
        if (!m) return std::nullopt;
        curEnd = m->second;
    }
    return std::make_pair(base->first, curEnd);
}

/// Returns the text that names `cp` in a diagnostic: its base pattern and how many continuations it has.
inline std::string describeGroup(const CheckPattern& cp) {
    std::string d = cp.pattern;
    if (!cp.continuations.empty())
        d += " (with " + std::to_string(cp.continuations.size()) +
             " CHECK-SAME/CHECK-NEXT continuation(s))";
    return d;
}

/// Implements `verifyPatterns` for `CheckOrder::Unordered`. The directives are checked in written order, and the first
/// that fails is reported.
inline std::string verifyPatternsUnordered(const std::string& output,
                                           const std::vector<CheckPattern>& patterns) {
    std::vector<std::string> lines;  // filled when the first pattern with continuations is reached
    bool linesSplit = false;
    for (const auto& cp : patterns) {
        if (cp.negated) {
            if (patternMatches(output, cp.pattern)) {
                return "Unexpected pattern (CHECK-NOT): " + cp.pattern;
            }
            continue;
        }
        if (cp.continuations.empty()) {
            if (!patternMatches(output, cp.pattern)) {
                return "Missing pattern: " + cp.pattern;
            }
            continue;
        }
        if (!linesSplit) {
            lines = splitLines(output);
            linesSplit = true;
        }
        if (!groupMatches(lines, cp)) {
            return "Missing pattern: " + describeGroup(cp);
        }
    }
    return "";  // Success
}

/// Implements `verifyPatterns` for `CheckOrder::Ordered`.
///
/// CHECK-NOTs are checked first, then the CHECK-LABELs are placed, then the directives of each block. Each search takes
/// the first match it can and never goes back, so a CHECK-DAG placed early can take the only text that would have
/// matched a later one.
inline std::string verifyPatternsOrdered(const std::string& output,
                                         const std::vector<CheckPattern>& patterns) {
    for (const auto& cp : patterns) {
        if (cp.negated && findPatternInRange(output, 0, output.size(), cp.pattern)) {
            return "Unexpected pattern (CHECK-NOT): " + cp.pattern;
        }
    }

    // The message for a group not found from `from` up to `to`. If the base pattern matches there, the message blames a
    // continuation, which is wrong for a CHECK-DAG refused for overlapping another. If it does not, and
    // `findGroupInRange` finds the group in the whole output, the message says where.
    auto missing = [&](const CheckPattern& cp, size_t from, size_t to,
                       const char* what) -> std::string {
        std::string msg = "Missing pattern" + std::string(what) + ": " + describeGroup(cp);
        if (auto base = findPatternInRange(output, from, to, cp.pattern)) {
            msg += " -- the first match of the base pattern (output line " +
                   std::to_string(lineNumberAt(output, base->first)) +
                   ") fails a CHECK-SAME/CHECK-NEXT continuation";
        } else if (auto any = findGroupInRange(output, 0, output.size(), cp)) {
            msg += " -- out of order: it only matches at output line " +
                   std::to_string(lineNumberAt(output, any->first)) +
                   ", outside the allowed window (output lines " +
                   std::to_string(lineNumberAt(output, from)) + ".." +
                   std::to_string(lineNumberAt(output, to)) + ")";
        }
        return msg;
    };

    // The labels: their indexes in `patterns`, and where each matched.
    std::vector<size_t> labelIdx;
    std::vector<std::pair<size_t, size_t>> labelMatch;
    size_t cur = 0;
    for (size_t i = 0; i < patterns.size(); ++i) {
        const CheckPattern& cp = patterns[i];
        if (cp.negated || cp.kind != CheckPattern::Kind::Label) continue;
        auto m = findGroupInRange(output, cur, output.size(), cp);
        if (!m) return missing(cp, cur, output.size(), " (CHECK-LABEL)");
        labelIdx.push_back(i);
        labelMatch.push_back(*m);
        cur = m->second;
    }

    // Matches the directives with indexes from `first` up to `last` in the output from `from` up to `to`. Returns the
    // diagnostic, or an empty string if all match.
    auto matchBlock = [&](size_t first, size_t last, size_t from,
                          size_t to) -> std::string {
        size_t cursor = from;
        for (size_t i = first; i < last;) {
            const CheckPattern& cp = patterns[i];
            if (cp.negated) { ++i; continue; }
            if (cp.kind != CheckPattern::Kind::Dag) {
                auto m = findGroupInRange(output, cursor, to, cp);
                if (!m) return missing(cp, cursor, to, "");
                cursor = m->second;
                ++i;
                continue;
            }
            // A run of CHECK-DAGs, which a CHECK-NOT does not end. Each is searched for from `cursor`, and the span of
            // its whole group must not overlap that of another in the run.
            std::vector<std::pair<size_t, size_t>> taken;
            size_t groupEnd = cursor;
            for (; i < last && (patterns[i].negated ||
                                patterns[i].kind == CheckPattern::Kind::Dag);
                 ++i) {
                const CheckPattern& dag = patterns[i];
                if (dag.negated) continue;
                size_t s = cursor;
                std::optional<std::pair<size_t, size_t>> m;
                while ((m = findGroupInRange(output, s, to, dag))) {
                    bool overlaps = false;
                    for (const auto& t : taken)
                        if (m->first < t.second && t.first < m->second) overlaps = true;
                    if (!overlaps) break;
                    s = m->first + 1;
                }
                if (!m) return missing(dag, cursor, to, " (CHECK-DAG)");
                taken.push_back(*m);
                groupEnd = std::max(groupEnd, m->second);
            }
            cursor = groupEnd;
        }
        return "";
    };

    size_t firstBlockEnd = labelIdx.empty() ? patterns.size() : labelIdx[0];
    size_t firstBlockTo = labelMatch.empty() ? output.size() : labelMatch[0].first;
    std::string err = matchBlock(0, firstBlockEnd, 0, firstBlockTo);
    if (!err.empty()) return err;
    for (size_t k = 0; k < labelIdx.size(); ++k) {
        size_t last = k + 1 < labelIdx.size() ? labelIdx[k + 1] : patterns.size();
        size_t to = k + 1 < labelMatch.size() ? labelMatch[k + 1].first : output.size();
        err = matchBlock(labelIdx[k] + 1, last, labelMatch[k].second, to);
        if (!err.empty()) return err + " (in the block of CHECK-LABEL: " +
                                 patterns[labelIdx[k]].pattern + ")";
    }
    return "";  // Success
}

}  // namespace detail

/// Checks `output` against `patterns`, reading their order as `order` says. Returns an empty string if every directive
/// is satisfied, and otherwise a message about one that is not.
///
/// A positive pattern must match, together with its continuations. A CHECK-NOT pattern must match nowhere in `output`,
/// whatever the order. With no patterns the result is success, so a caller that expects some must check for that.
inline std::string verifyPatterns(const std::string& output,
                                   const std::vector<CheckPattern>& patterns,
                                   CheckOrder order = CheckOrder::Ordered) {
    return order == CheckOrder::Ordered ? detail::verifyPatternsOrdered(output, patterns)
                                        : detail::verifyPatternsUnordered(output, patterns);
}

// ----------------------------------------------------------------------------
// Process directives. Each must start its line, so that prose which mentions one is not picked up. What follows is what
// the harnesses do with them; what each reader below accepts is said there.
//
// The native harnesses are the JIT harness (ElmE2ETestBase.hpp) and the AOT runner (aot_e2e_main.cpp), which runs
// executables, or eco-run with its eco-run engine. The JS runner is test/scripts/run-js-e2e.js, the stock-Elm runner
// run-elm-e2e.js, and the JVM runner run-jvm-e2e.js. In the JIT harness each program runs in a child process, in one of
// two modes. In *process-output mode* the harness judges how the process ended and what it printed. In *test mode* the
// child itself compares the program's output with the CHECK lines.
//
// Which tests run, and what counts as passing:
//
//   -- LINUX-ONLY: <reason>
//                    The test needs Linux, for example for /dev/full. The runners skip it on any other host, except
//                    that the JS and stock-Elm runners fail it in a suite where they allow no skips.
//   -- JS-ONLY: <reason>
//                    The test checks behaviour that only JavaScript output has, such as rejecting a port payload type
//                    that native code accepts. The native harnesses and the JVM runner skip it. The JS and stock-Elm
//                    runners run it.
//   -- SKIP-JVM: <reason>
//                    The JVM runner skips the test, for behaviour the JVM backend cannot have, and rejects the line if
//                    it has no reason. It is not read here.
//   -- LEVEL-DEPENDENT: <reason>
//                    The program behaves differently at different optimization levels. Unbounded recursion, for
//                    example, may be folded away at -O2 and overflow the stack at -O0. The eco-run engine of the AOT
//                    runner skips it if the flags forwarded to `eco-run`, or `ECO_RUN_TIER`, may leave code at another
//                    level than -O2, because no outcome of such a run would be wrong. The `-O0` that the runner itself
//                    passes in dev mode is not taken into account. Elsewhere the test runs as usual.
//   -- XFAIL-NATIVE: <reason>
//                    The run is expected to fail in the native harnesses. A wrong output, a wrong exit status or a
//                    crash is reported as a pass (XFAIL), and a successful run as a failure (XPASS), so that a mark no
//                    longer needed is noticed. A test that does not compile still fails, and under `eco-run` so does a
//                    timeout or a failure that is not the program's. The other runners ignore the line, so there the
//                    test must pass.
//   -- COMPILE-ERROR: <what>
//                    The compiler must reject the program. The test passes if compiling fails and the CHECK lines, of
//                    which there must be at least one, match the compiler's output. Nothing is run, so directives about
//                    the run do not apply. The JIT harness and the stock-Elm and JVM runners perform the check, and
//                    take such a file as a test even without a `main`. The AOT runner lists it as skipped if it has a
//                    `main`, and otherwise passes over it. The JS runner does not know the directive.
//   -- DIVERGENCE: <how Elm behaves instead>
//                    Documentation, which no harness acts on. It says how Elm 0.19.1 differs from the behaviour that
//                    the test's CHECK lines expect. Most tests with this line are in test/eco-divergence.
//
// How the JIT harness compiles a test, unless it is a COMPILE-ERROR test, for which these lines have no effect. The
// other runners do nothing with them:
//
//   -- TEXT-MLIR: <why>
//                    The compiler writes the MLIR as text, not bytecode, which keeps its text printer tested. Setting
//                    ECO_TEXT_MLIR=1 asks for the same in every such compile.
//   -- CONFIG: <json>
//                    The JSON becomes the compiler's `--config` file, for a test of a setting that is not the default,
//                    such as `{ "aggPromote": false }`. A setting that native code refuses cannot be used. The other
//                    runners that compile the test do so without it, so the CHECK lines must hold there too.
//   -- CHECK-MODE: optimized
//                    The test's CHECK-MLIR lines, which are CHECK directives with the prefix `-- CHECK-MLIR:` that the
//                    JIT harness matches against the compiled MLIR, describe what the compiler makes in optimized
//                    mode, through passes that dev mode turns off. When ECO_E2E_DEV_MODE asks for dev mode, those lines
//                    are not checked, but the program still runs and its output is. The value is looked at only in
//                    such a run.
//
// How the program runs:
//
//   -- EXIT: <n>     The exit status to expect. In the JIT harness the line also puts the test into process-output
//                    mode, where the default is 0; test mode does not check the status. The AOT runner checks the
//                    status only if the line is present. The JS, stock-Elm and JVM runners expect 0 without it.
//   -- STDIN: <text> Text for the program's standard input. Without it standard input is empty.
//   -- STDIN-DELAY-MS: <n>
//                    Standard input is a pipe that stays open and empty for n milliseconds; the `-- STDIN:` text, if
//                    any, is then written and the pipe closed. The JIT harness counts from just before it calls the
//                    compiled `main`, so that compiling does not use up the delay; the others from about the start of
//                    the process.
//   -- ENV: NAME=VALUE
//                    An environment variable for the program, seen from the start of its process. `${VAR}` in VALUE
//                    stands for a variable the harness supplies, such as ECO_TEST_PORT, a free port for this test, or
//                    one in the harness's own environment. The addresses of the HTTP test server are there only in
//                    suites that start it.
//   -- UNSETENV: NAME [NAME...]
//                    The program runs without these variables. The JIT harness removes them in the child, after the
//                    child's own start-up code has run; the others start the program without them.
//   -- RLIMIT-FSIZE: <bytes>
//                    The largest size to which the program may extend a file, set as RLIMIT_FSIZE with SIGXFSZ ignored,
//                    so that a write past it fails with EFBIG and does not kill the process. If the harness captures
//                    standard output in a file, the limit covers that file too, so keep it above what the test prints.
//                    Where the `prlimit` program is missing, the JavaScript runners treat the test as they do a
//                    LINUX-ONLY test on another host.
//
// On Windows the JIT harness runs no tests. Its code there would fail a test with STDIN, STDIN-DELAY-MS or
// RLIMIT-FSIZE.
//
// The box census is the runtime's count of heap objects made to hold one Int, Float or Char:
//
//   -- BOXES: <n>    At most n such boxes may be made, counted from the start of the program's process, so that
//                    building its flags and echoing its ports count too. The JIT harness turns the census on with
//                    ECO_BOX_CENSUS_OUT. In a build with ECO_FORBID_PRIMITIVE_BOXES, which is the default, the first
//                    such box aborts the test's process instead, whatever n is, and XFAIL-BOXES does not excuse that.
//                    In other builds, a failure for exceeding the limit names the census file. The harness also sets
//                    ECO_INLINE_ALLOC=0, which the count does not depend on. The JVM runner has a census of its own,
//                    and does not count the boxes on its allow-list against n. The AOT runner only checks that the line
//                    is well formed, and the other runners ignore it.
//   -- XFAIL-BOXES: <reason>
//                    Only the BOXES check is expected to fail, with XFAIL and XPASS as for XFAIL-NATIVE. The JIT
//                    harness and the JVM runner reject it without a `-- BOXES:` line.
//
// Other directives, such as FLAGS, SKIP-AOT and SKIP-JS, are read by the harnesses that use them, not here.
// ----------------------------------------------------------------------------

namespace detail {
/// Calls `fn` with the rest of each line of `content` that starts with `marker`, in file order. The rest is a
/// `std::string` without the line end, a `\r` included, that lasts only for the call. An exception from `fn` ends the
/// walk. `marker` must not be null.
template <class Fn>
inline void forEachDirectiveLine(const std::string& content, const char* marker, Fn fn) {
    const size_t mlen = std::strlen(marker);
    size_t pos = 0;
    while (pos < content.size()) {
        size_t eol = content.find('\n', pos);
        if (eol == std::string::npos) eol = content.size();
        if (eol - pos >= mlen && content.compare(pos, mlen, marker) == 0) {
            std::string rest = content.substr(pos + mlen, eol - pos - mlen);
            if (!rest.empty() && rest.back() == '\r') rest.pop_back();
            fn(rest);
        }
        pos = eol + 1;
    }
}
} // namespace detail

/// Returns the status in the first `-- EXIT:` line of `content`, or `std::nullopt` if there is none. Throws
/// `std::runtime_error` if that line does not hold exactly one `int`, so that a caller can report a mistyped line;
/// later lines are not looked at. `marker`, which must not be null, replaces the text that such a line starts with.
inline std::optional<int> extractExitDirective(const std::string& content,
                                               const char* marker = "-- EXIT:") {
    std::optional<int> result;
    detail::forEachDirectiveLine(content, marker, [&](const std::string& rest) {
        if (result) return;
        std::string t = trimCheckPattern(rest);
        size_t used = 0;
        int v = 0;
        try {
            v = std::stoi(t, &used);
        } catch (...) {
            used = 0;
        }
        if (t.empty() || used != t.size()) {
            throw std::runtime_error("malformed EXIT directive: '" + rest + "'");
        }
        result = v;
    });
    return result;
}

/// Returns the text of all `-- STDIN:` lines of `content`, joined in order with nothing between them, or `std::nullopt`
/// if there is none.
///
/// One space after the colon is dropped. `\n`, `\t` and `\\` stand for a newline, a tab and a backslash, and any other
/// backslash for itself. A line adds a newline only where it says `\n`. `marker`, which must not be null, replaces the
/// text that such a line starts with.
inline std::optional<std::string> extractStdinDirective(const std::string& content,
                                                        const char* marker = "-- STDIN:") {
    std::optional<std::string> result;
    detail::forEachDirectiveLine(content, marker, [&](const std::string& rest) {
        std::string text = (!rest.empty() && rest[0] == ' ') ? rest.substr(1) : rest;
        std::string out;
        for (size_t i = 0; i < text.size(); i++) {
            if (text[i] == '\\' && i + 1 < text.size()) {
                char n = text[i + 1];
                if (n == 'n') { out += '\n'; i++; continue; }
                if (n == 't') { out += '\t'; i++; continue; }
                if (n == '\\') { out += '\\'; i++; continue; }
            }
            out += text[i];
        }
        if (!result) result = std::string();
        *result += out;
    });
    return result;
}

/// Returns why a native harness must skip the test, or `std::nullopt` if it can run.
///
/// A `-- JS-ONLY:` line is a reason on every host, and a `-- LINUX-ONLY:` line on a harness not compiled for Linux. The
/// text starts with the directive's name, followed by what its first line says, or "no reason given".
inline std::optional<std::string> hostSkipReason(const std::string& content) {
    std::optional<std::string> jsOnly;
    detail::forEachDirectiveLine(content, "-- JS-ONLY:", [&](const std::string& rest) {
        if (jsOnly) return;
        std::string t = trimCheckPattern(rest);
        bool blank = t.find_first_not_of(" \t") == std::string::npos;
        jsOnly = "JS-ONLY: " + (blank ? std::string("no reason given") : t);
    });
    if (jsOnly) return jsOnly;
#if defined(__linux__)
    return std::nullopt;
#else
    std::optional<std::string> result;
    detail::forEachDirectiveLine(content, "-- LINUX-ONLY:", [&](const std::string& rest) {
        if (result) return;
        std::string t = trimCheckPattern(rest);
        bool blank = t.find_first_not_of(" \t") == std::string::npos;
        result = "LINUX-ONLY: " + (blank ? std::string("no reason given") : t);
    });
    return result;
#endif
}

/// Returns the reason in the first `-- XFAIL-NATIVE:` line of `content`, "no reason given" if it is blank, or
/// `std::nullopt` if there is no such line.
inline std::optional<std::string> xfailNativeReason(const std::string& content) {
    std::optional<std::string> result;
    detail::forEachDirectiveLine(content, "-- XFAIL-NATIVE:", [&](const std::string& rest) {
        if (result) return;
        std::string t = trimCheckPattern(rest);
        bool blank = t.find_first_not_of(" \t") == std::string::npos;
        result = blank ? std::string("no reason given") : t;
    });
    return result;
}

/// Returns the description in the first `-- COMPILE-ERROR:` line of `content`, "no description given" if it is blank,
/// or `std::nullopt` if there is no such line, which means that the program is expected to compile.
inline std::optional<std::string> compileErrorDirective(const std::string& content) {
    std::optional<std::string> result;
    detail::forEachDirectiveLine(content, "-- COMPILE-ERROR:", [&](const std::string& rest) {
        if (result) return;
        std::string t = trimCheckPattern(rest);
        bool blank = t.find_first_not_of(" \t") == std::string::npos;
        result = blank ? std::string("no description given") : t;
    });
    return result;
}

/// Returns whether `content` has a `-- TEXT-MLIR:` line.
inline bool textMlirDirective(const std::string& content) {
    bool found = false;
    detail::forEachDirectiveLine(content, "-- TEXT-MLIR:", [&](const std::string&) { found = true; });
    return found;
}

/// Returns the JSON in the first `-- CONFIG:` line of `content`, or `std::nullopt` if there is none. Throws
/// `std::runtime_error` if its text does not start with `{`. Beyond that the JSON is not checked.
inline std::optional<std::string> configDirective(const std::string& content) {
    std::optional<std::string> result;
    detail::forEachDirectiveLine(content, "-- CONFIG:", [&](const std::string& rest) {
        if (result) return;
        std::string t = trimCheckPattern(rest);
        const auto b = t.find_first_not_of(" \t");
        if (b == std::string::npos || t[b] != '{')
            throw std::runtime_error("-- CONFIG: needs a JSON object on the same line");
        result = t;
    });
    return result;
}

/// Returns whether `content` has a `-- CHECK-MODE: optimized` line, which says that its CHECK-MLIR lines hold in
/// optimized mode only. Throws `std::runtime_error` if any `-- CHECK-MODE:` line has another value.
inline bool checkModeOptimizedDirective(const std::string& content) {
    bool found = false;
    detail::forEachDirectiveLine(content, "-- CHECK-MODE:", [&](const std::string& rest) {
        const auto b = rest.find_first_not_of(" \t");
        const auto e = rest.find_last_not_of(" \t");
        const std::string v = b == std::string::npos ? "" : rest.substr(b, e - b + 1);
        if (v != "optimized")
            throw std::runtime_error("-- CHECK-MODE: '" + v + "' (the only mode is 'optimized')");
        found = true;
    });
    return found;
}

/// Returns the reason in the `-- LEVEL-DEPENDENT:` line of `content`, or `std::nullopt` if there is none. Throws
/// `std::runtime_error` for a line without a reason, or for a second line.
inline std::optional<std::string> levelDependentReason(const std::string& content) {
    std::optional<std::string> result;
    detail::forEachDirectiveLine(content, "-- LEVEL-DEPENDENT:", [&](const std::string& rest) {
        if (result) throw std::runtime_error("two -- LEVEL-DEPENDENT: lines (at most one is allowed)");
        const std::string t = trimCheckPattern(rest);
        const size_t b = t.find_first_not_of(" \t");
        if (b == std::string::npos) throw std::runtime_error("-- LEVEL-DEPENDENT: needs a reason");
        result = t.substr(b);
    });
    return result;
}

/// Returns the name and value of each `-- ENV:` line of `content`, in file order. The value has the blanks at its end
/// removed and its `${VAR}`s left as written. Throws `std::runtime_error` for a line without `=`, or with a name that
/// is empty or holds a space, a tab or `$`. `marker`, which must not be null, replaces the text that such a line starts
/// with.
inline std::vector<std::pair<std::string, std::string>> extractEnvDirectives(
        const std::string& content, const char* marker = "-- ENV:") {
    std::vector<std::pair<std::string, std::string>> out;
    detail::forEachDirectiveLine(content, marker, [&](const std::string& rest) {
        std::string t = trimCheckPattern(rest);
        const size_t eq = t.find('=');
        std::string name = eq == std::string::npos ? t : t.substr(0, eq);
        bool ok = eq != std::string::npos && !name.empty() &&
                  name.find_first_of(" \t$") == std::string::npos;
        if (!ok) throw std::runtime_error("malformed ENV directive (want NAME=VALUE): '" + rest + "'");
        out.push_back({name, t.substr(eq + 1)});
    });
    return out;
}

/// Returns the names in all `-- UNSETENV:` lines of `content`, in file order; a line may hold several, separated by
/// whitespace. Throws `std::runtime_error` for a line with no name, or with a name that holds `=` or `$`. `marker`,
/// which must not be null, replaces the text that such a line starts with.
inline std::vector<std::string> extractUnsetenvDirectives(const std::string& content,
                                                          const char* marker = "-- UNSETENV:") {
    std::vector<std::string> out;
    detail::forEachDirectiveLine(content, marker, [&](const std::string& rest) {
        std::istringstream names(rest);
        size_t before = out.size();
        for (std::string name; names >> name;) {
            if (name.find_first_of("=$") != std::string::npos)
                throw std::runtime_error("malformed UNSETENV directive: '" + rest + "'");
            out.push_back(name);
        }
        if (out.size() == before) throw std::runtime_error("empty UNSETENV directive");
    });
    return out;
}

namespace detail {
/// Returns the number in the first line of `content` that starts with `marker`, or `std::nullopt` if there is none.
/// Throws `std::runtime_error` if that line holds anything but 1 to 18 decimal digits; later lines are not looked at.
/// `marker` must not be null.
inline std::optional<long long> extractCountDirective(const std::string& content, const char* marker) {
    std::optional<long long> result;
    detail::forEachDirectiveLine(content, marker, [&](const std::string& rest) {
        if (result) return;
        std::string t = trimCheckPattern(rest);
        bool ok = !t.empty() && t.size() <= 18 &&
                  t.find_first_not_of("0123456789") == std::string::npos;
        if (!ok) throw std::runtime_error(std::string("malformed ") + marker + " directive: '" + rest + "'");
        result = std::stoll(t);
    });
    return result;
}
} // namespace detail

/// Returns the limit in bytes in the first `-- RLIMIT-FSIZE:` line of `content`, or `std::nullopt` if there is none.
/// Throws `std::runtime_error` if that line does not hold a whole number of at most 18 digits.
inline std::optional<long long> extractRlimitFsizeDirective(const std::string& content) {
    return detail::extractCountDirective(content, "-- RLIMIT-FSIZE:");
}

/// Returns the delay in milliseconds in the first `-- STDIN-DELAY-MS:` line of `content`, or `std::nullopt` if there is
/// none. Throws `std::runtime_error` if that line does not hold a whole number of at most 18 digits.
inline std::optional<long long> extractStdinDelayMsDirective(const std::string& content) {
    return detail::extractCountDirective(content, "-- STDIN-DELAY-MS:");
}

/// Returns the largest number of boxed Ints, Floats and Chars that the first `-- BOXES:` line of `content` allows, or
/// `std::nullopt` if there is none. Throws `std::runtime_error` if that line does not hold a whole number of at most 18
/// digits.
inline std::optional<long long> extractBoxesDirective(const std::string& content) {
    return detail::extractCountDirective(content, "-- BOXES:");
}

/// Returns the reason in the first `-- XFAIL-BOXES:` line of `content`, "no reason given" if it is blank, or
/// `std::nullopt` if there is no such line. That the test also has a `-- BOXES:` line is for the caller to check.
inline std::optional<std::string> xfailBoxesReason(const std::string& content) {
    std::optional<std::string> result;
    detail::forEachDirectiveLine(content, "-- XFAIL-BOXES:", [&](const std::string& rest) {
        if (result) return;
        std::string t = trimCheckPattern(rest);
        bool blank = t.find_first_not_of(" \t") == std::string::npos;
        result = blank ? std::string("no reason given") : t;
    });
    return result;
}

/// Returns `value` with each `${VAR}` replaced by what `lookup` returns for `VAR`, and each `$$` by `$`. Any other `$`
/// stands for itself, and replacement text is not expanded again.
///
/// `lookup` takes the name as a `const std::string&` and returns a `std::optional<std::string>`, empty for a variable
/// it does not know. Throws `std::runtime_error` for such a variable and for a `${` that is not closed.
template <class Lookup>
inline std::string expandDirectiveVars(const std::string& value, Lookup lookup) {
    std::string out;
    for (size_t i = 0; i < value.size(); i++) {
        if (value[i] != '$') { out += value[i]; continue; }
        if (i + 1 < value.size() && value[i + 1] == '$') { out += '$'; i++; continue; }
        if (i + 1 < value.size() && value[i + 1] == '{') {
            const size_t close = value.find('}', i + 2);
            if (close == std::string::npos)
                throw std::runtime_error("unterminated ${ in ENV value '" + value + "'");
            const std::string name = value.substr(i + 2, close - i - 2);
            std::optional<std::string> v = lookup(name);
            if (!v)
                throw std::runtime_error("ENV value '" + value + "': ${" + name +
                                         "} is not known to this harness (is it a suite"
                                         " that starts the HTTP test server?)");
            out += *v;
            i = close;
            continue;
        }
        out += '$';
    }
    return out;
}

/// Returns the name and value of each `-- ENV:` line of `content`, in file order, with each `${VAR}` in a value
/// replaced from `known` or, for a variable not there, from this process's environment.
///
/// Throws `std::runtime_error` for a malformed `-- ENV:` or `-- UNSETENV:` line, a `${` that is not closed, a variable
/// found in neither place, or a name that both directives give.
inline std::vector<std::pair<std::string, std::string>> resolveEnvDirectives(
        const std::string& content,
        const std::vector<std::pair<std::string, std::string>>& known = {}) {
    auto env = extractEnvDirectives(content);
    const auto unset = extractUnsetenvDirectives(content);
    for (auto& kv : env) {
        if (std::find(unset.begin(), unset.end(), kv.first) != unset.end())
            throw std::runtime_error("ENV and UNSETENV both name " + kv.first);
        kv.second = expandDirectiveVars(kv.second, [&](const std::string& name)
                                                        -> std::optional<std::string> {
            for (const auto& k : known)
                if (k.first == name) return k.second;
            if (const char* e = std::getenv(name.c_str())) return std::string(e);
            return std::nullopt;
        });
    }
    return env;
}

} // namespace eco_test
