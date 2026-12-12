// RegexOracle: runs the vendored SRELL exactly as elm-kernel-cpp/src/regex/RegexExports.cpp does
// (basic_regex<char16_t, UnitTraits>, regex_iterator over a std::u16string), to record the native
// results that RegexCorpus.java pins. Built and run by RegexCorpusGen.py; not part of any build.
// stdin: lines "flags\tpatternhex\tinputhex" (4 hex digits per UTF-16 unit; flags: i, m or -).
// stdout per line: "C<code>" compile failure, else "M" + for each match " idx:len:subs" where
// subs is a comma list of start+len or "-"; then " E<code>" if the iterator threw.
#include "srell.hpp"  // elm-kernel-cpp/vendor (-I)
#include <iostream>
#include <string>
template <class charT>
struct UnitTraits : public srell::regex_traits<charT> {
    typedef srell::re_detail::utf_traits_core<charT> utf_traits;
};
using UnitRegex = srell::basic_regex<char16_t, UnitTraits<char16_t>>;
using U16Iter = std::u16string::const_iterator;
using UnitIterator = srell::regex_iterator<U16Iter, char16_t, UnitTraits<char16_t>>;
using UnitMatch = srell::match_results<U16Iter>;
static std::u16string unhex(const std::string& s) {
  std::u16string out;
  for (size_t i = 0; i + 4 <= s.size(); i += 4) out.push_back((char16_t)std::stoul(s.substr(i, 4), nullptr, 16));
  return out;
}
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
