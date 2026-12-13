// checkpatterns-dump.cpp — the C++ side of `run-jvm-e2e.js --self-test`'s parser comparison
// (plans/jvm-phase2-03-runner.md step 9): reads each test source named on the command line with
// the one authoritative reader, test/CheckPatterns.hpp, and prints what it found in the record
// format of selftest.js dumpRecord(), which prints the same records from jvm-e2e/directives.js.
// The two outputs must be identical. Built by the self-test (`c++ -std=c++20 -I test`) into
// <build>/test-jvm/tools/; not part of any CMake target.
//
// Per file: "FILE <path>", then one line per item, values escaped by esc():
//   P <neg> <kind> <pattern> [<&|/><continuation>]...   each CHECK-family pattern (-- CHECK:)
//   M <neg> <pattern> ...                              each CHECK-MLIR-family pattern
//   EXIT|STDIN|CE|FSIZE|DELAY|BOXES|XFB <value>        when present (XFB: the -- XFAIL-BOXES: reason)
//   ENV <name>=<value>, UNSET <name>
//   V <which> <diagnostic>   verifyPatterns(Unordered) against: the source itself (src), the empty
//                            output (empty) and the patterns' own text one per line (self)
//   ERR <what>               a directive the reader rejects (the rest of the record is then empty)
#include "CheckPatterns.hpp"

#include <fstream>
#include <iostream>
#include <iterator>

namespace {

std::string esc(const std::string& s) {
    static const char* hex = "0123456789abcdef";
    std::string o;
    for (unsigned char c : s) {
        if (c == '\\') o += "\\\\";
        else if (c < 0x20 || c >= 0x7f) { o += "\\x"; o += hex[c >> 4]; o += hex[c & 15]; }
        else o += static_cast<char>(c);
    }
    return o;
}

const char* kindName(eco_test::CheckPattern::Kind k) {
    switch (k) {
        case eco_test::CheckPattern::Kind::Dag: return "dag";
        case eco_test::CheckPattern::Kind::Label: return "label";
        default: return "check";
    }
}

void dumpPatterns(const char* tag, const std::vector<eco_test::CheckPattern>& ps) {
    for (const auto& p : ps) {
        std::cout << tag << ' ' << (p.negated ? 1 : 0) << ' ' << kindName(p.kind) << ' ' << esc(p.pattern);
        for (const auto& c : p.continuations) {
            std::cout << ' ' << (c.kind == eco_test::CheckPattern::Continuation::Kind::SameLine ? '&' : '/') << esc(c.pattern);
        }
        std::cout << '\n';
    }
}

void dumpFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::cout << "FILE " << path << '\n';
    try {
        auto ps = eco_test::extractCheckPatterns(content, "-- CHECK:", "-- CHECK-NOT:");
        auto ms = eco_test::extractCheckPatterns(content, "-- CHECK-MLIR:", "-- CHECK-MLIR-NOT:");
        auto exit = eco_test::extractExitDirective(content);
        auto stdinText = eco_test::extractStdinDirective(content);
        auto ce = eco_test::compileErrorDirective(content);
        auto fsize = eco_test::extractRlimitFsizeDirective(content);
        auto delay = eco_test::extractStdinDelayMsDirective(content);
        auto boxes = eco_test::extractBoxesDirective(content);
        auto xfb = eco_test::xfailBoxesReason(content);
        auto env = eco_test::extractEnvDirectives(content);
        auto unset = eco_test::extractUnsetenvDirectives(content);
        dumpPatterns("P", ps);
        dumpPatterns("M", ms);
        if (exit) std::cout << "EXIT " << *exit << '\n';
        if (stdinText) std::cout << "STDIN " << esc(*stdinText) << '\n';
        if (ce) std::cout << "CE " << esc(*ce) << '\n';
        if (fsize) std::cout << "FSIZE " << *fsize << '\n';
        if (delay) std::cout << "DELAY " << *delay << '\n';
        if (boxes) std::cout << "BOXES " << *boxes << '\n';
        if (xfb) std::cout << "XFB " << esc(*xfb) << '\n';
        for (const auto& [k, v] : env) std::cout << "ENV " << esc(k) << '=' << esc(v) << '\n';
        for (const auto& n : unset) std::cout << "UNSET " << esc(n) << '\n';
        std::string self;
        for (const auto& p : ps) {
            self += p.pattern + "\n";
            for (const auto& c : p.continuations) self += c.pattern + "\n";
        }
        const auto U = eco_test::CheckOrder::Unordered;
        std::cout << "V src " << esc(eco_test::verifyPatterns(content, ps, U)) << '\n';
        std::cout << "V empty " << esc(eco_test::verifyPatterns("", ps, U)) << '\n';
        std::cout << "V self " << esc(eco_test::verifyPatterns(self, ps, U)) << '\n';
    } catch (const std::exception& e) {
        std::cout << "ERR " << esc(e.what()) << '\n';
    }
}

}  // namespace

int main(int argc, char** argv) {
    for (int i = 1; i < argc; i++) dumpFile(argv[i]);
    return 0;
}
