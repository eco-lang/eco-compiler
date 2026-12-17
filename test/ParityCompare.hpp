// ParityCompare.hpp — the comparison of two runs of one E2E program, the native executable and
// eco-run on the same MLIR, for the parity engine of the AOT runner (aot_e2e_main.cpp
// --engine=parity; plans/eco-run-jit-10-parity-gate.md, Design 5).
//
// Each run is the merged stdout + stderr capture the CHECK oracle reads, plus its exit status and
// terminating signal. Before the outputs are compared both are normalised, in this order:
//   1. the GC statistics block is cut: from the first line that starts with `[gc-stats] ` (and the
//      one empty line before it) to the end. The block is printed once, at exit, after everything
//      the program printed. Its exit reason (between `[gc-stats] ` and ` — `) is compared on its
//      own: equal when both runs have the block; a block in one run only is a difference when the
//      two binaries are built with the same statistics setting (`statsConfigEqual`);
//   2. the run's own ECO_TEST_PORT number, where it stands as a whole number, becomes
//      `<ECO_TEST_PORT>` (the two runs get different free ports);
//   3. every match of each `-- PARITY-MASK:` regex becomes `<MASK>`.
// There is no rule for addresses or times: a test that prints one needs a mask.

#pragma once

#include "CheckPatterns.hpp"

#include <algorithm>
#include <fstream>
#include <map>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

namespace eco_test {

// One run as the parity engine saw it.
struct ParityRun {
    std::string output;   // merged stdout + stderr, as captured
    int exitCode = 0;
    int termSignal = 0;   // 0: not signalled
    int port = 0;         // the ECO_TEST_PORT this run had, 0 for none
};

// A run's output after Design 5's normalisation.
struct Normalised {
    std::string text;
    bool hasGcStats = false;
    std::string gcReason;   // between "[gc-stats] " and " — "
};

namespace parity_detail {

inline std::vector<std::string> splitLines(const std::string& s) {
    std::vector<std::string> out;
    size_t pos = 0;
    while (pos < s.size()) {
        size_t eol = s.find('\n', pos);
        if (eol == std::string::npos) eol = s.size();
        out.push_back(s.substr(pos, eol - pos));
        pos = eol + 1;
    }
    return out;
}

inline std::string runStatus(const ParityRun& r) {
    return r.termSignal != 0 ? "signal:" + std::to_string(r.termSignal)
                             : "exit:" + std::to_string(r.exitCode);
}

inline void writeFile(const std::string& path, const std::string& text) {
    if (path.empty()) return;
    std::ofstream f(path, std::ios::binary);
    f << text;
}

} // namespace parity_detail

// Design 5 rules 1-3 on one output. `port` 0 leaves port numbers alone.
inline Normalised normalizeForParity(const std::string& in, int port,
                                     const std::vector<std::regex>& masks) {
    Normalised n;
    std::string out = in;
    size_t g = out.rfind("[gc-stats] ", 0) == 0 ? 0 : out.find("\n[gc-stats] ");
    if (g != std::string::npos) {
        if (out[g] == '\n') ++g;   // g: start of the header line
        n.hasGcStats = true;
        const size_t r = g + std::string("[gc-stats] ").size();
        const size_t dash = out.find(" \xE2\x80\x94 ", r);   // " — "
        const size_t eol = out.find('\n', r);
        n.gcReason = out.substr(r, std::min(dash, eol) - r);
        size_t cut = g;
        if (cut >= 2 && out[cut - 1] == '\n' && out[cut - 2] == '\n') --cut;   // the header's "\n"
        out.erase(cut);
    }
    if (port > 0) {
        const std::regex p("(^|[^0-9])" + std::to_string(port) + "(?![0-9])");
        out = std::regex_replace(out, p, "$1<ECO_TEST_PORT>");
    }
    for (const auto& m : masks) out = std::regex_replace(out, m, "<MASK>");
    n.text = std::move(out);
    return n;
}

// "" when the two runs agree under `spec`; else the report: a reason line
// `PARITY: <what> differs (<aName> <status>, <bName> <status>)`, then detail lines. On an output
// difference the two normalised texts are written to `aNormPath` / `bNormPath` (when not empty).
inline std::string compareParity(const ParityRun& a, const char* aName,
                                 const ParityRun& b, const char* bName,
                                 const ParitySpec& spec, bool statsConfigEqual,
                                 const std::string& aNormPath, const std::string& bNormPath) {
    using parity_detail::runStatus;
    if (spec.mode == ParitySpec::Mode::Skip) return "";
    const std::string statuses = std::string("(") + aName + " " + runStatus(a) + ", " + bName +
                                 " " + runStatus(b) + ")";
    auto differs = [&](const std::string& what) { return "PARITY: " + what + " differs " + statuses; };

    if (a.termSignal != b.termSignal) return differs("signal");
    if (a.termSignal == 0 && a.exitCode != b.exitCode) return differs("exit status");

    std::vector<std::regex> masks;
    for (const auto& m : spec.masks) masks.emplace_back(m, std::regex::ECMAScript);
    const Normalised na = normalizeForParity(a.output, a.port, masks);
    const Normalised nb = normalizeForParity(b.output, b.port, masks);

    if (na.hasGcStats && nb.hasGcStats && na.gcReason != nb.gcReason) {
        return differs("gc-stats reason") + "\n" + aName + ": [gc-stats] " + na.gcReason + "\n" +
               bName + ": [gc-stats] " + nb.gcReason;
    }
    if (na.hasGcStats != nb.hasGcStats && statsConfigEqual) {
        return differs("gc-stats in one run only") + "\nthe GC statistics block is printed by " +
               (na.hasGcStats ? aName : bName) + " only";
    }

    if (spec.mode == ParitySpec::Mode::ExitOnly) return "";

    const std::vector<std::string> la = parity_detail::splitLines(na.text);
    const std::vector<std::string> lb = parity_detail::splitLines(nb.text);

    if (spec.mode == ParitySpec::Mode::Unordered) {
        std::map<std::string, long> count;
        for (const auto& l : la) ++count[l];
        for (const auto& l : lb) --count[l];
        for (const auto& [line, c] : count) {
            if (c == 0) continue;
            parity_detail::writeFile(aNormPath, na.text);
            parity_detail::writeFile(bNormPath, nb.text);
            std::ostringstream d;
            d << differs("output lines") << "\n"
              << "the line \"" << line << "\" occurs " << (c > 0 ? c : -c) << " more time(s) in "
              << (c > 0 ? aName : bName) << "\n"
              << "normalised outputs: " << aNormPath << " " << bNormPath;
            return d.str();
        }
        return "";
    }

    if (na.text == nb.text) return "";
    size_t i = 0;
    while (i < la.size() && i < lb.size() && la[i] == lb[i]) ++i;
    parity_detail::writeFile(aNormPath, na.text);
    parity_detail::writeFile(bNormPath, nb.text);
    std::ostringstream d;
    d << differs("output") << "\n";
    if (i == la.size() && i == lb.size()) {
        d << "the outputs differ only in their final newline\n"
          << "normalised outputs: " << aNormPath << " " << bNormPath;
        return d.str();
    }
    d << "first difference at line " << (i + 1) << "\n";
    auto context = [&](const char* name, const std::vector<std::string>& lines) {
        if (i >= lines.size()) {
            d << name << ": (ends after " << lines.size() << " lines)\n";
            return;
        }
        for (size_t k = i; k < lines.size() && k < i + 3; ++k)
            d << name << ":" << (k + 1) << ": " << lines[k] << "\n";
    };
    context(aName, la);
    context(bName, lb);
    d << "normalised outputs: " << aNormPath << " " << bNormPath;
    return d.str();
}

} // namespace eco_test
