// The comment lines that say how to run an Elm test and what it must print, its *directives*, have more than one
// reader. The C++ one is test/CheckPatterns.hpp, and the JVM test runner has its own in JavaScript, `directives.js`. If
// the two came to disagree, a test could check one thing natively and another on the JVM without anyone noticing.
//
// This program is the C++ half of a comparison of the two. It reads each file named on its command line with
// CheckPatterns.hpp and prints a record of what it found. `dumpRecord` in `selftest.js` builds the same kind of record
// from `directives.js`, and `run-jvm-e2e.js --self-test` compares the two, file by file. That self-test also compiles
// this program, which is in no CMake target. If it finds no C++ compiler, it skips the comparison and does not count
// that as a failure. The program judges nothing: a file with a rejected directive does not change its exit status,
// which is 0.
//
// The printed text, its order and its spacing are a protocol: change them only together with `dumpRecord`. A record is
// the line `FILE <path>`, then these lines, in this order. `esc` escapes the values, but not the numbers or the path.
//
//   P <neg> <kind> <pattern> [<&|/><continuation>]...
//                      One CHECK directive with the prefix `-- CHECK:`. <neg> is 1 for a CHECK-NOT and 0 otherwise, and
//                      <kind> is `check`, `dag` or `label`. A CHECK-SAME attached to it follows `&`, a CHECK-NEXT `/`.
//   M ...              The same for the prefix `-- CHECK-MLIR:`.
//   EXIT, STDIN, CE, FSIZE, DELAY, BOXES, XFB, each followed by a value
//                      The directives EXIT, STDIN, COMPILE-ERROR, RLIMIT-FSIZE, STDIN-DELAY-MS, BOXES and XFAIL-BOXES,
//                      each only if the file has it.
//   ENV <name>=<value> One `-- ENV:` line, with any `${VAR}` in the value left as written.
//   UNSET <name>       One name from an `-- UNSETENV:` line.
//   V <which> <diagnostic>
//                      The result of matching the P patterns, in `CheckOrder::Unordered`, against one text. The
//                      diagnostic is empty if each positive pattern matches, with its continuations, and no CHECK-NOT
//                      does. There are three such lines: `src` is for the file itself, `empty` for an empty text, and
//                      `self` for the patterns' own texts, continuations and CHECK-NOTs included, one to a line.
//
// If the reader rejects a directive, `ERR <message>` is the only line after `FILE`. The self-test ignores the message,
// so two readers that reject a file for different reasons count as agreeing.
//
// Among what is not compared: the directives with no line above, such as XFAIL-NATIVE, CONFIG and LINUX-ONLY; matching
// the M patterns; and matching in `CheckOrder::Ordered`, which `directives.js` does not have.
#include "CheckPatterns.hpp"

#include <fstream>
#include <iostream>
#include <iterator>

namespace {

/// Returns `s` with each backslash doubled and each byte outside printable ASCII written as `\x` and two lowercase hex
/// digits, so that a value never breaks its line. Spaces are kept, so a space inside a pattern looks like the one that
/// separates two fields.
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

/// Returns the name of `k` in a P or M line, a string literal.
const char* kindName(eco_test::CheckPattern::Kind k) {
    switch (k) {
        case eco_test::CheckPattern::Kind::Dag: return "dag";
        case eco_test::CheckPattern::Kind::Label: return "label";
        default: return "check";
    }
}

/// Prints one line for each pattern in `ps`, starting with `tag`, which must not be null.
void dumpPatterns(const char* tag, const std::vector<eco_test::CheckPattern>& ps) {
    for (const auto& p : ps) {
        std::cout << tag << ' ' << (p.negated ? 1 : 0) << ' ' << kindName(p.kind) << ' ' << esc(p.pattern);
        for (const auto& c : p.continuations) {
            std::cout << ' ' << (c.kind == eco_test::CheckPattern::Continuation::Kind::SameLine ? '&' : '/') << esc(c.pattern);
        }
        std::cout << '\n';
    }
}

/// Prints the record of the file at `path`. A file that cannot be opened gives the record of an empty one.
void dumpFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::cout << "FILE " << path << '\n';
    // Everything is read before anything more is printed, so a rejected directive leaves no partial record.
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

/// Prints the record of each file named on the command line, in order.
int main(int argc, char** argv) {
    for (int i = 1; i < argc; i++) dumpFile(argv[i]);
    return 0;
}
