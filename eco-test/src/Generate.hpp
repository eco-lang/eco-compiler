//===- Generate.hpp - Runner.elm from its template ---------------------------===//
//
// The generated project's `src/Runner.elm` imports every test module that exposes a test and hands the
// tests to `Eco.Test.Worker.worker` (the contract with plan 10): the plain `Test` values in one list and the
// `IndexedSuite` values in another (plans/eco-0.3.0-elm-explorations-09-eco-test-front-end.md, Design 6).
// The template is `eco-test/templates/Runner.elm`, compiled into eco-test.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TEST_GENERATE_H
#define ECO_TEST_GENERATE_H

#include "Discover.hpp"

#include <string>
#include <vector>

namespace Elm::EcoTest {

// Renders `templateText` for `tests`:
//   - `{{ imports }}` becomes the sorted `import M` lines of the modules that hold a test;
//   - `{{ plain_tests }}` and `{{ indexed_suites }}` become the sorted `M.name` entries of each kind joined by
//     "\n    , ", as elm-test-rs joins them, and an empty list `[ {{ ... }} ]` becomes `[]`.
std::string renderRunner(const std::string& templateText, const std::vector<ExposedTest>& tests);

// Renders the built-in template (`templates/Runner.elm`) for `tests`.
std::string renderRunner(const std::vector<ExposedTest>& tests);

// Returns the text of `templates/Tests.elm`, the first test module `eco-test init` writes.
std::string initialTestsModule();

} // namespace Elm::EcoTest

#endif // ECO_TEST_GENERATE_H
