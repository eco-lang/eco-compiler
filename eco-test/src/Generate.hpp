//===- Generate.hpp - Runner.elm from its template ---------------------------===//
//
// The program that runs a project's tests has to name each of them, because an Elm program cannot look up the values
// of its modules while it runs. This component writes the Elm source that does so.
//
// That source is the module `Runner`, called the runner here. It imports the modules that hold the tests, puts the
// tests in two lists, and passes the lists to the function `worker` of the Elm module `Eco.Test.Worker`, which runs
// the tests it is asked to run and reports their results. There are two lists because there are two sorts of test
// with different Elm types: plain tests, of type `Test`, and indexed suites, of type `IndexedSuite`. `ExposedTest`
// says which sort a test is.
//
// The runner is made from a template, an Elm file with placeholders where the imports and the two lists go. The
// imports and both lists are sorted, so the order in which the tests are given does not affect the text. The order of
// the lists matters because one entry can hold many single tests, and `Eco.Test.Worker` numbers those in the order of
// the lists: in another order a single test could get another number.
//
// The component also supplies the example test module that `eco-test init` writes. The template and the example are the
// files `Runner.elm` and `Tests.elm` in `eco-test/templates`. Their text is compiled in, so neither is read at run
// time.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TEST_GENERATE_H
#define ECO_TEST_GENERATE_H

#include "Discover.hpp"

#include <string>
#include <vector>

namespace Elm::EcoTest {

/// Returns `templateText` with its placeholders filled in for `tests`:
///
///   - `{{ imports }}` becomes a line `import M` for each module `M` in `tests`, sorted and with each module once;
///   - `{{ plain_tests }}` becomes the plain tests, each written `M.name`, sorted and joined by "\n    , ", which gives
///     an Elm list with one entry on each line;
///   - `{{ indexed_suites }}` becomes the indexed suites in the same form.
///
/// The template supplies the brackets of a list. If a list has no entries, `[ {{ plain_tests }} ]`, spaces included,
/// becomes `[]`, and a placeholder that is not in such brackets is removed.
///
/// A placeholder must be spelled exactly as here. One that is missing from the template is not reported, and what
/// belongs there is then missing from the result. A test that is in `tests` twice is listed twice.
std::string renderRunner(const std::string& templateText, const std::vector<ExposedTest>& tests);

/// Returns the source of the runner for `tests`: the built-in template, filled in as the other overload describes. With
/// no tests, both lists are empty.
std::string renderRunner(const std::vector<ExposedTest>& tests);

/// Returns the source of the example test module. The module is called `Tests` and exposes one plain test, `suite`,
/// which groups two small tests.
std::string initialTestsModule();

} // namespace Elm::EcoTest

#endif // ECO_TEST_GENERATE_H
