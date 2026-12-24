// The JVM fixture runner, `test/scripts/run-jvm-fixtures.js`, reads the RUN lines and CHECK directives of `.mlir`
// fixtures with JavaScript ports of the C++ code that the native harness uses. If a port drifted from the C++, the two
// back ends would be tested against different readings of the same fixture. This program prints what the C++ code makes
// of each fixture it is given, so that the runner's self-test (`run-jvm-fixtures.js --self-test`, in `selftest.js`
// beside this file) can compare that with what the ports make of it.
//
// The C++ code comes from two places. `parseRunLines`, `isExpectedFail`, `unsetEnvNames` and `runsInProcess` are in
// `test/codegen/CodegenIsolatedTest.hpp`, which also includes the JIT, so the self-test copies only the text it needs
// from there into a generated header, `fixture-dump-native.hpp`. The matcher is in `test/CheckPatterns.hpp`, which the
// generated header includes. The self-test then compiles this file with the C++ compiler, unless the binary from an
// earlier run is newer than this file, the generated header and `test/CheckPatterns.hpp`. No CMake target builds it.
//
// The input, on stdin, has one item per line with tabs between its parts. A line that starts with neither `F` and a tab
// nor `O` and a tab is ignored, and so is one with nothing after that tab.
//
//   F <fixture path>        starts a fixture
//   O <name> <file>         an output text, to be matched against the patterns of the fixture started before it
//
// The output is a protocol: the self-test compares it line by line with the text its own `dumpFixture` builds, so a
// change here needs the same change there. For each fixture it has these records, in this order. Text taken from a
// fixture, a name or a message goes through `esc`; `<i>` is the number of a RUN line, counted from 1; a flag is 0 or 1;
// `<a;b>` is a list joined by `;`.
//
//   FILE <path>
//   XFAIL <flag>            whether the fixture is marked as expected to fail
//   UNSET <name>            one for each name under `// UNSETENV:`
//   RUN <i> <not> <crash> <in-process> <emit mode> env=<a;b> args=<a;b> prefixes=<a;b>
//                           one for each RUN line. If the RUN lines cannot be parsed, a single `RUNERR <message>` takes
//                           their place and ends the fixture.
//
// The next records follow for each RUN line in turn. A fixture without RUN lines has one made-up RUN record, which has
// no prefixes, and none of these.
//
//   P <i> <negated> <check|dag|label> <pattern> [<&|/><continuation>]...
//                           one for each `CheckPattern` that `extractCheckPatternsForPrefixes` returns for the line's
//                           prefixes. `&` marks an attached CHECK-SAME and `/` an attached CHECK-NEXT. If the
//                           directives cannot be parsed, a single `PERR <i> <message>` takes the place of the P and V
//                           records of this line.
//   V <i> <name> <message>  the verdict of `verifyPatterns`, with the directives in order, on one text: the fixture
//                           itself (`src`), an empty text (`empty`), then each `O` text. The message is empty if
//                           the text passes, and `no directive` if there is no `CheckPattern` for the prefixes.
//
// Among what is not shown, and so not compared: the N of a RUN line with `not --status=N`.
#include "fixture-dump-native.hpp"

#include <fstream>
#include <iostream>
#include <iterator>

namespace {

/// Returns `s` with each backslash doubled and each byte outside printable ASCII written as `\xNN`, in lowercase hex,
/// so that a record stays on one line. Spaces are kept, so a value may contain them.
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

/// Returns the elements of `v` separated by `;`. A `;` inside an element is not marked.
std::string join(const std::vector<std::string>& v) {
    std::string o;
    for (size_t i = 0; i < v.size(); i++) o += (i ? ";" : "") + v[i];
    return o;
}

/// Returns the bytes of the file at `path`, or an empty string if it cannot be opened.
std::string slurp(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

/// Returns the word that a P record uses for `k`. The pointer is to a string literal, so it stays valid.
const char* kindName(eco_test::CheckPattern::Kind k) {
    switch (k) {
        case eco_test::CheckPattern::Kind::Dag: return "dag";
        case eco_test::CheckPattern::Kind::Label: return "label";
        default: return "check";
    }
}

/// Prints the records of the fixture at `path`, as the file comment lists them. `outs` has the name and the path of
/// each `O` text, in the order in which their verdicts are printed.
void dumpFixture(const std::string& path, const std::vector<std::pair<std::string, std::string>>& outs) {
    using namespace CodegenIsolatedTest;
    std::string content = slurp(path);
    std::cout << "FILE " << esc(path) << '\n';
    std::cout << "XFAIL " << (isExpectedFail(content) ? 1 : 0) << '\n';
    for (const auto& n : unsetEnvNames(content)) std::cout << "UNSET " << esc(n) << '\n';
    std::vector<RunLine> runs;
    try {
        runs = parseRunLines(content);
    } catch (const std::exception& e) {
        std::cout << "RUNERR " << esc(e.what()) << '\n';
        return;
    }
    std::vector<std::pair<std::string, std::string>> texts;
    for (const auto& [name, file] : outs) texts.push_back({name, slurp(file)});
    for (size_t i = 0; i < runs.size(); i++) {
        const RunLine& r = runs[i];
        std::cout << "RUN " << i + 1 << ' ' << r.expectFail << ' ' << r.expectCrash << ' '
                  << runsInProcess(r, content) << ' ' << esc(r.emitMode) << " env=" << esc(join(r.env))
                  << " args=" << esc(join(r.ecocArgs)) << " prefixes=" << esc(join(r.prefixes)) << '\n';
    }
    for (size_t i = 0; i < runs.size(); i++) {
        const RunLine& r = runs[i];
        if (r.prefixes.empty()) continue;
        std::vector<eco_test::CheckPattern> ps;
        try {
            ps = eco_test::extractCheckPatternsForPrefixes(content, r.prefixes);
        } catch (const std::exception& e) {
            std::cout << "PERR " << i + 1 << ' ' << esc(e.what()) << '\n';
            continue;
        }
        for (const auto& p : ps) {
            std::cout << "P " << i + 1 << ' ' << (p.negated ? 1 : 0) << ' ' << kindName(p.kind) << ' ' << esc(p.pattern);
            for (const auto& c : p.continuations)
                std::cout << ' ' << (c.kind == eco_test::CheckPattern::Continuation::Kind::SameLine ? '&' : '/') << esc(c.pattern);
            std::cout << '\n';
        }
        std::vector<std::pair<std::string, std::string>> all = {{"src", content}, {"empty", ""}};
        all.insert(all.end(), texts.begin(), texts.end());
        for (const auto& [name, text] : all) {
            std::string d = ps.empty() ? "no directive" : eco_test::verifyPatterns(text, ps);
            std::cout << "V " << i + 1 << ' ' << esc(name) << ' ' << esc(d) << '\n';
        }
    }
}

}  // namespace

/// Reads the input to its end and prints the records of each fixture. A fixture is printed once the next `F` line, or
/// the end of the input, shows that its `O` lines are complete.
///
/// Returns 0 whatever the records say: an error in a fixture is itself a record.
int main() {
    std::string line, current;
    std::vector<std::pair<std::string, std::string>> outs;
    bool have = false;
    while (std::getline(std::cin, line)) {
        if (line.size() > 2 && line[0] == 'F' && line[1] == '\t') {
            if (have) dumpFixture(current, outs);
            current = line.substr(2);
            outs.clear();
            have = true;
        } else if (line.size() > 2 && line[0] == 'O' && line[1] == '\t') {
            size_t t = line.find('\t', 2);
            outs.push_back({line.substr(2, t - 2), line.substr(t + 1)});
        }
    }
    if (have) dumpFixture(current, outs);
    return 0;
}
