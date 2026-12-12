// fixture-dump.cpp — the C++ side of `run-jvm-fixtures.js --self-test` (jvm-fixtures/selftest.js):
// reads fixtures with the native harness's own code — CodegenIsolatedTest::parseRunLines,
// unsetEnvNames, isExpectedFail, runsInProcess (copied verbatim out of
// test/codegen/CodegenIsolatedTest.hpp into fixture-dump-native.hpp by the self-test, because that
// header pulls in the JIT) and eco_test::extractCheckPatternsForPrefixes / verifyPatterns
// (CheckOrder::Ordered) from test/CheckPatterns.hpp — and prints records in the format of
// selftest.js dumpFixture(). The two outputs must be identical. Built by the self-test with
// `c++ -std=c++20 -I test -I <gen dir>` into <build>/test-jvm/fixtures/tools/; no CMake target.
//
// Input (stdin), one item per line, tab-separated:
//   F <fixture path>             starts a fixture
//   O <name> <output file>       an output to verify every RUN line's patterns against
// Output per fixture (values escaped by esc()):
//   FILE <path> / XFAIL <0|1> / UNSET <name>...
//   RUN <i> <not> <crash> <inproc> <emit> env=<a;b> args=<a;b> prefixes=<a;b>   or  RUNERR <message>
//   P <i> <neg> <kind> <pattern> [<&|/><continuation>]...                         or  PERR <i> <message>
//   V <i> <output name> <diagnostic>   (`no directive` when the prefixes name no directive)
#include "fixture-dump-native.hpp"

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

std::string join(const std::vector<std::string>& v) {
    std::string o;
    for (size_t i = 0; i < v.size(); i++) o += (i ? ";" : "") + v[i];
    return o;
}

std::string slurp(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

const char* kindName(eco_test::CheckPattern::Kind k) {
    switch (k) {
        case eco_test::CheckPattern::Kind::Dag: return "dag";
        case eco_test::CheckPattern::Kind::Label: return "label";
        default: return "check";
    }
}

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
