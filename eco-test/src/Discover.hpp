//===- Discover.hpp - Test files, module names and the exposed tests -------===//
//
// Finding the tests has two halves (plans/eco-0.3.0-elm-explorations-09-eco-test-front-end.md, Design 5):
//
//   - the test files, as elm-test-rs finds them: with no argument, every `.elm` file under `<root>/tests`;
//     otherwise each argument is a file, a directory (its `.elm` files) or a glob (`*`, `?`, `[...]`, and `**`
//     for any number of directories). A file's module name is its path relative to the source directory
//     that holds it, and two files may not claim the same module;
//   - the exposed values of those modules that are tests, read from the `exposed.json` that `eco make
//     --exposed-types` writes. A value is kept when its `head` holds `elm-explorations/test`'s `Test.Test`
//     (the alias, for `suite : Test`) or `Test.Internal.Test` (an unannotated test), which makes it a plain
//     test, or `eco/test`'s `Test.Indexed.IndexedSuite`, which makes it an indexed suite.
//
// Only `collectTestFiles` touches the file system.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TEST_DISCOVER_H
#define ECO_TEST_DISCOVER_H

#include <filesystem>
#include <string>
#include <vector>

namespace Elm::EcoTest {

/**
 * A test module: its file and module name.
 */
struct TestFile {
    std::filesystem::path path;  // Absolute and normalized.
    std::string moduleName;      // As in `module X.Y exposing ...`.
};

/**
 * An exposed value that the runner will run.
 */
struct ExposedTest {
    enum class Kind { Plain, Indexed } kind = Kind::Plain;
    std::string moduleName;  // Its module.
    std::string name;        // Its name.
};

// The version of `exposed.json` this eco-test reads.
inline constexpr int kExposedTypesVersion = 1;

// Collects the test files: every `.elm` file under `<root>/tests` when `args` is empty, otherwise the files
// the arguments name (relative arguments are taken from `cwd`). Gives each its module name from the
// directories in `sourceDirs` (absolute). Returns false with `error` set (elm-test-rs's messages when nothing
// is found) on failure. The files come sorted by path, without repeats.
bool collectTestFiles(const std::filesystem::path& root, const std::filesystem::path& cwd,
                      const std::vector<std::filesystem::path>& sourceDirs, const std::vector<std::string>& args,
                      std::vector<TestFile>& out, std::string& error);

// Gives the module name of `file` (absolute) from the source directory in `sourceDirs` that holds it, the
// deepest one when several do. Returns false with `error` set when none does or the path is no module name.
bool moduleNameFor(const std::filesystem::path& file, const std::vector<std::filesystem::path>& sourceDirs,
                   std::string& out, std::string& error);

// Checks that no two files claim the same module. Returns false with `error` naming them otherwise.
bool checkDistinctModules(const std::vector<TestFile>& files, std::string& error);

// Tells whether the path component `name` matches the glob component `pattern` (`*`, `?`, `[abc]`, `[a-z]`,
// `[!a]`).
bool globComponentMatches(const std::string& pattern, const std::string& name);

// Reads `exposed.json` text and returns the values that are tests, sorted by module and then name. Returns
// false with `error` set when the text is not version 1 of the format.
bool classifyExposed(const std::string& json, std::vector<ExposedTest>& out, std::string& error);

} // namespace Elm::EcoTest

#endif // ECO_TEST_DISCOVER_H
