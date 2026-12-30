//===- Generate.cpp - Runner.elm from its template ---------------------------===//

#include "Generate.hpp"

#include "RunnerTemplate.hpp"
#include "TestsTemplate.hpp"

#include <algorithm>
#include <set>

namespace Elm::EcoTest {

namespace {

/// Replaces every occurrence of `from` in `text` by `to`. The text put in is not searched again. `from` must not be
/// empty.
void replaceAll(std::string& text, const std::string& from, const std::string& to) {
    size_t pos = 0;
    while ((pos = text.find(from, pos)) != std::string::npos) {
        text.replace(pos, from.size(), to);
        pos += to.size();
    }
}

/// Replaces the placeholder `{{ name }}` in `text` by `entries`, in the order given and joined by "\n    , ". If there
/// are no entries, `[ {{ name }} ]` becomes `[]`, and any other `{{ name }}` is removed.
void fillList(std::string& text, const std::string& name, const std::vector<std::string>& entries) {
    const std::string placeholder = "{{ " + name + " }}";
    if (entries.empty()) {
        replaceAll(text, "[ " + placeholder + " ]", "[]");
        replaceAll(text, placeholder, "");
        return;
    }
    std::string joined;
    for (const std::string& entry : entries) {
        joined += (joined.empty() ? "" : "\n    , ") + entry;
    }
    replaceAll(text, placeholder, joined);
}

} // namespace

std::string renderRunner(const std::string& templateText, const std::vector<ExposedTest>& tests) {
    std::set<std::string> modules;
    std::vector<std::string> plain;
    std::vector<std::string> indexed;
    for (const ExposedTest& test : tests) {
        modules.insert(test.moduleName);
        (test.kind == ExposedTest::Kind::Indexed ? indexed : plain).push_back(test.moduleName + "." + test.name);
    }
    std::sort(plain.begin(), plain.end());
    std::sort(indexed.begin(), indexed.end());
    std::string imports;
    for (const std::string& module : modules) {
        imports += (imports.empty() ? "" : "\n") + std::string("import ") + module;
    }
    std::string text = templateText;
    replaceAll(text, "{{ imports }}", imports);
    fillList(text, "plain_tests", plain);
    fillList(text, "indexed_suites", indexed);
    return text;
}

std::string renderRunner(const std::vector<ExposedTest>& tests) {
    return renderRunner(kRunnerTemplate, tests);
}

std::string initialTestsModule() {
    return kTestsTemplate;
}

} // namespace Elm::EcoTest
