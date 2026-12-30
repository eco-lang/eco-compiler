// Prints what the native regex engine gives for a list of cases, so that the JVM kernel's own engine, a port of it, can
// be compared with it.
//
// The native engine is the vendored SRELL library, set up here as `elm-kernel/src/regex/RegexExports.cpp` sets it up:
// the same traits, the same iterator and the same syntax flags. That file explains how this differs from a JavaScript
// regex. The settings are a copy, so a change to them there must be made here too.
//
// `RegexCorpusGen.py`, beside this file, compiles this program, runs it, and writes a selection of the results into
// `RegexCorpus.java`, with a digest in place of the result for a long subject. `RegexTest.java` checks the JVM engine
// against that file. No CMake target builds this program, and it checks nothing itself.
//
// Input, on stdin, is one case a line, as three fields separated by tabs:
//
// - the flags: `i` to ignore case, `m` for multiline, both, or `-` for neither;
// - the pattern, as 4 hex digits for each UTF-16 code unit;
// - the subject, in the same form. An empty pattern or subject is an empty field.
//
// Output, on stdout, is one line for each case, with SRELL's error codes as decimal numbers:
//
// - `C<code>` if the pattern does not compile;
// - otherwise `M`, then ` <start>:<length>:<groups>` for each match in turn, then ` E<code>` if the search threw. The
//   groups are separated by commas, each `<start>+<length>`, or `-` if it took no part in the match. A pattern with no
//   groups leaves that part empty. Starts and lengths count code units, and starts are from the beginning of the
//   subject.
//
// The matches found before a search threw are printed, although the native kernel's functions discard them. A case's
// output stops after 10,001 matches with nothing to say so. The input is trusted: a malformed line may give a
// meaningless result or end the program with an uncaught exception, and no time limit guards a pattern that SRELL never
// finishes with.
#include "srell.hpp"  // elm-kernel/vendor (-I)
#include <iostream>
#include <string>
/// SRELL traits that read each `charT` as one character, so that a surrogate pair is two characters, not one.
template <class charT>
struct UnitTraits : public srell::regex_traits<charT> {
    typedef srell::re_detail::utf_traits_core<charT> utf_traits;
};
/// A pattern compiled to match UTF-16 code units one at a time.
using UnitRegex = srell::basic_regex<char16_t, UnitTraits<char16_t>>;
/// A position in a subject. It is good only while that string exists and is not changed.
using U16Iter = std::u16string::const_iterator;
/// An iterator over the successive matches of a `UnitRegex` in a subject. A default-constructed one is the end. It
/// refers to the regex and the subject, which must both outlive it.
using UnitIterator = srell::regex_iterator<U16Iter, char16_t, UnitTraits<char16_t>>;
/// The result of one search, empty if nothing matched. Submatch 0 is the whole match, and the capture groups follow.
/// The submatches are ranges of the subject, and stay good only while the subject does.
using UnitMatch = srell::match_results<U16Iter>;
/// Returns the code units that `s` spells, 4 hex digits each. One to three characters left over at the end are ignored.
/// Throws `std::invalid_argument` if `std::stoul` finds no number at the start of a group.
static std::u16string unhex(const std::string& s) {
  std::u16string out;
  for (size_t i = 0; i + 4 <= s.size(); i += 4) out.push_back((char16_t)std::stoul(s.substr(i, 4), nullptr, 16));
  return out;
}
/// Reads cases from stdin until it ends and prints the result of each, in the formats given at the top of this file.
int main() {
  std::string line;
  while (std::getline(std::cin, line)) {
    size_t t1 = line.find('\t'), t2 = line.find('\t', t1 + 1);
    std::string flags = line.substr(0, t1);
    std::u16string pat = unhex(line.substr(t1 + 1, t2 - t1 - 1));
    std::u16string sub = unhex(line.substr(t2 + 1));
    srell::regex_constants::syntax_option_type f = srell::regex_constants::ECMAScript;
    if (flags.find('i') != std::string::npos) f |= srell::regex_constants::icase;
    if (flags.find('m') != std::string::npos) f |= srell::regex_constants::multiline;
    UnitRegex* re;
    try { re = new UnitRegex(pat.data(), pat.size(), f); }
    catch (const srell::regex_error& e) { std::cout << "C" << e.code() << "\n"; continue; }
    std::cout << "M";
    try {
      auto begin = UnitIterator(sub.cbegin(), sub.cend(), *re);
      auto end = UnitIterator();
      int count = 0;
      for (auto it = begin; it != end; ++it) {
        const UnitMatch& m = *it;
        std::cout << " " << m.position() << ":" << m.length() << ":";
        for (size_t i = 1; i < m.size(); ++i) {
          if (i > 1) std::cout << ",";
          if (m[i].matched) std::cout << (m[i].first - sub.cbegin()) << "+" << m[i].length();
          else std::cout << "-";
        }
        if (++count > 10000) break;
      }
    } catch (const srell::regex_error& e) { std::cout << " E" << e.code(); }
    std::cout << "\n";
    delete re;
  }
}
