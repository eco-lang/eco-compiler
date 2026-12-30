//===- DiscoverTest.cpp - Test files, exposed.json and Runner.elm ------------===//
//
// eco-test has to find a project's tests itself, and the Elm program that runs them, `Runner.elm`, has to name each
// one. A mistake in either step can leave tests out of a run without an error. These tests check the two components
// that take those steps, `Discover` and `Generate`.
//
// The tests that search for files make them in a `ScratchDir`, a directory of their own. The tests of `moduleNameFor`
// and `checkDistinctModules` use paths that need not exist, because those functions only compare text. `kExposed` is
// an `exposed.json`, the file in which the compiler lists the exposed values of each module with their types.
//
// What the tests establish:
//
//   - `discover/module-names`: a file is named by its path below the deepest source directory that holds it. A file
//     outside all of them is refused, also in a directory whose name only begins like a source directory's. So is a
//     file whose path below its source directory has a directory name that begins with a small letter.
//   - `discover/duplicate-modules`: two files with one module name are refused, and the error names the module and the
//     second file.
//   - `discover/glob-components`: `*`, `?` and a range are each tried with a name that matches and a name that does
//     not, a negated range with one that matches, and `*` and a plain letter with an empty name.
//   - `discover/collect-files`: with no arguments, the `.elm` files under `tests` are found in path order, without
//     those in `elm-stuff`, and a project with no `tests` directory gets an error that names `eco-test init`. A
//     directory relative to the working directory, and globs with `*` and `**`, find the expected number of files. A
//     file found twice is listed once. Patterns that find nothing, and a file that is not Elm, are errors. A linked
//     directory is searched, both with no arguments and by `**`.
//   - `discover/collect-duplicate-module`: `collectTestFiles` itself refuses two files with one module name.
//   - `discover/classify-exposed`: the four tests in `kExposed` are found, sorted by module and then by name, and the
//     other four values are left out. The kind is checked for the two tests in `Big.Suites` only.
//   - `discover/exposed-version-and-shape`: version 2, a missing version, text that is not JSON and a module without
//     values are refused. The error for version 2 names both versions. An empty list of modules is accepted.
//   - `generate/runner`: the whole text of the runner for the tests in `kExposed`.
//   - `generate/empty-lists`: with no tests, both lists are `[]` and no placeholder is left. With a template of the
//     test's own, the imports are sorted and not repeated, and the plain tests are sorted.
//   - `generate/initial-tests-module`: the example module's text begins with `module Tests exposing (suite)` and
//     contains `suite : Test`.
//
// Among what is not tested: a path to an Elm file as the only argument, cycles of links, directories that cannot be
// read, `[^a]` and a `[` that is not closed, a value whose `head` names both sorts of test, and whether the generated
// Elm compiles.
//
//===----------------------------------------------------------------------===//

#include "Discover.hpp"
#include "Generate.hpp"
#include "UnitTest.hpp"

#include <fstream>
#include <random>

using namespace Elm::EcoTest;
namespace fs = std::filesystem;

namespace {

/// A directory with a random name under the system's temporary directory, made by the constructor.
///
/// The destructor removes it with everything in it, and ignores a failure to do so. A copy would refer to the same
/// directory and remove it too, so a `ScratchDir` must not be copied.
struct ScratchDir {
    fs::path path;
    /// Creates the directory. Throws `std::filesystem::filesystem_error` if that fails.
    ScratchDir() {
        std::random_device rd;
        path = fs::temp_directory_path() / ("eco-test-unit-" + std::to_string(rd()));
        fs::create_directories(path);
    }
    ~ScratchDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    /// Writes `text` to the file `relative`, a path below the scratch directory, and creates the directories it needs.
    /// A failure to write the file is not reported.
    void file(const std::string& relative, const std::string& text = "") const {
        fs::create_directories((path / relative).parent_path());
        std::ofstream(path / relative) << text;
    }
};

/// An `exposed.json` with two modules and eight values, four of which are tests.
///
/// `Tests` has two plain tests: `suite`, whose `head` has the alias `Test.Test` and the type it stands for, and
/// `inferred`, whose `head` has only the latter. Its other values are a function that returns a test, a list of tests,
/// an `Int`, and `fake`, whose type is called `Test` but belongs to the project. `Big.Suites` has an indexed suite,
/// `million`, and a plain test, `aliased`, whose type is the project's own alias of `Test`. Neither the modules nor the
/// values of `Big.Suites` are in alphabetical order, so a sorted result differs from the order here.
const char* const kExposed = R"({
    "version": 1,
    "modules": [
        {
            "name": "Tests",
            "values": [
                { "name": "suite", "type": "Test.Test",
                  "head": [ { "package": "elm-explorations/test", "module": "Test", "name": "Test" },
                            { "package": "elm-explorations/test", "module": "Test.Internal", "name": "Test" } ] },
                { "name": "inferred", "type": "Test.Test",
                  "head": [ { "package": "elm-explorations/test", "module": "Test.Internal", "name": "Test" } ] },
                { "name": "helper", "type": "Basics.Int -> Test.Test", "head": [] },
                { "name": "many", "type": "List.List Test.Test", "head": [] },
                { "name": "count", "type": "Basics.Int",
                  "head": [ { "package": "elm/core", "module": "Basics", "name": "Int" } ] },
                { "name": "fake", "type": "Tests.Test",
                  "head": [ { "package": "author/project", "module": "Tests", "name": "Test" } ] }
            ]
        },
        {
            "name": "Big.Suites",
            "values": [
                { "name": "million", "type": "Test.Indexed.IndexedSuite",
                  "head": [ { "package": "eco/test", "module": "Test.Indexed", "name": "IndexedSuite" } ] },
                { "name": "aliased", "type": "Big.Suites.Wrapped",
                  "head": [ { "package": "author/project", "module": "Big.Suites", "name": "Wrapped" },
                            { "package": "elm-explorations/test", "module": "Test", "name": "Test" },
                            { "package": "elm-explorations/test", "module": "Test.Internal", "name": "Test" } ] }
            ]
        }
    ]
})";

} // namespace

ECO_UNIT_TEST("discover/module-names") {
    const std::vector<fs::path> dirs = {"/p/src", "/p/tests", "/p/tests/deep"};
    std::string name;
    std::string error;
    ECO_CHECK(moduleNameFor("/p/tests/Foo/BarTest.elm", dirs, name, error));
    ECO_CHECK_EQ(name, std::string("Foo.BarTest"));
    ECO_CHECK(moduleNameFor("/p/tests/deep/Nested.elm", dirs, name, error));
    ECO_CHECK_EQ(name, std::string("Nested"));
    ECO_CHECK(moduleNameFor("/p/src/Main.elm", dirs, name, error));
    ECO_CHECK_EQ(name, std::string("Main"));
    ECO_CHECK(!moduleNameFor("/q/Other.elm", dirs, name, error));
    ECO_CHECK(error.find("not in a source directory") != std::string::npos);
    ECO_CHECK(!moduleNameFor("/p/tests/lower/Case.elm", dirs, name, error));
    ECO_CHECK(error.find("\"lower\"") != std::string::npos);
    ECO_CHECK(!moduleNameFor("/p/srcx/Main.elm", dirs, name, error));
}

ECO_UNIT_TEST("discover/duplicate-modules") {
    std::string error;
    std::vector<TestFile> files = {{"/p/tests/A.elm", "A"}, {"/p/src/B.elm", "B"}};
    ECO_CHECK(checkDistinctModules(files, error));
    files.push_back({"/p/lib/A.elm", "A"});
    ECO_CHECK(!checkDistinctModules(files, error));
    ECO_CHECK(error.find("claim the module A") != std::string::npos);
    ECO_CHECK(error.find("/p/lib/A.elm") != std::string::npos);
}

ECO_UNIT_TEST("discover/glob-components") {
    ECO_CHECK(globComponentMatches("*.elm", "Foo.elm"));
    ECO_CHECK(!globComponentMatches("*.elm", "Foo.elmx"));
    ECO_CHECK(globComponentMatches("*Test*.elm", "ATestB.elm"));
    ECO_CHECK(globComponentMatches("?oo.elm", "Foo.elm"));
    ECO_CHECK(!globComponentMatches("?oo.elm", "Fooo.elm"));
    ECO_CHECK(globComponentMatches("[A-C]*.elm", "Bar.elm"));
    ECO_CHECK(!globComponentMatches("[A-C]*.elm", "Dar.elm"));
    ECO_CHECK(globComponentMatches("[!A-C]*.elm", "Dar.elm"));
    ECO_CHECK(globComponentMatches("*", ""));
    ECO_CHECK(!globComponentMatches("a", ""));
}

ECO_UNIT_TEST("discover/collect-files") {
    ScratchDir dir;
    dir.file("tests/ATest.elm");
    dir.file("tests/Sub/BTest.elm");
    dir.file("tests/notes.txt");
    dir.file("tests/elm-stuff/Hidden.elm");
    dir.file("src/Main.elm");
    const std::vector<fs::path> sources = {dir.path / "src", dir.path / "tests"};
    std::vector<TestFile> files;
    std::string error;
    ECO_CHECK(collectTestFiles(dir.path, dir.path, sources, {}, files, error));
    ECO_CHECK_EQ(files.size(), size_t(2));
    if (files.size() == 2) {
        ECO_CHECK_EQ(files[0].moduleName, std::string("ATest"));
        ECO_CHECK_EQ(files[1].moduleName, std::string("Sub.BTest"));
    }
    // Both arguments find ATest.elm.
    ECO_CHECK(collectTestFiles(dir.path, dir.path, sources, {"tests/ATest.elm", "tests/**/*Test.elm"}, files, error));
    ECO_CHECK_EQ(files.size(), size_t(2));
    ECO_CHECK(collectTestFiles(dir.path, dir.path / "tests", sources, {"Sub"}, files, error));
    ECO_CHECK_EQ(files.size(), size_t(1));
    ECO_CHECK(collectTestFiles(dir.path, dir.path, sources, {"src/*.elm"}, files, error));
    ECO_CHECK_EQ(files.size(), size_t(1));
    ECO_CHECK(!collectTestFiles(dir.path, dir.path, sources, {"tests/Nope*.elm", "x.elm"}, files, error));
    ECO_CHECK_EQ(error, std::string("No file was found matching your pattern: tests/Nope*.elm x.elm"));
    ECO_CHECK(!collectTestFiles(dir.path, dir.path, sources, {"tests/notes.txt"}, files, error));
    ECO_CHECK(error.find("not an Elm file") != std::string::npos);
    // The module is named from the link's path. The directory it leads to is in no source directory, so a file named
    // from there would be refused. Making the link needs the system's permission, and the test fails without it.
    dir.file("elsewhere/Linked/CTest.elm");
    std::error_code linkError;
    fs::create_directory_symlink(dir.path / "elsewhere" / "Linked", dir.path / "tests" / "Linked", linkError);
    ECO_CHECK(!linkError);
    ECO_CHECK(collectTestFiles(dir.path, dir.path, sources, {}, files, error));
    ECO_CHECK_EQ(files.size(), size_t(3));
    if (files.size() == 3) {
        ECO_CHECK_EQ(files[1].moduleName, std::string("Linked.CTest"));
    }
    ECO_CHECK(collectTestFiles(dir.path, dir.path, sources, {"tests/**/CTest.elm"}, files, error));
    ECO_CHECK_EQ(files.size(), size_t(1));
    ScratchDir empty;
    ECO_CHECK(!collectTestFiles(empty.path, empty.path, {empty.path / "tests"}, {}, files, error));
    ECO_CHECK(error.find("No file was found in your tests/ directory") != std::string::npos);
    ECO_CHECK(error.find("eco-test init") != std::string::npos);
}

ECO_UNIT_TEST("discover/collect-duplicate-module") {
    ScratchDir dir;
    dir.file("tests/A.elm");
    dir.file("other/A.elm");
    std::vector<TestFile> files;
    std::string error;
    ECO_CHECK(!collectTestFiles(dir.path, dir.path, {dir.path / "tests", dir.path / "other"}, {"tests", "other"},
                                files, error));
    ECO_CHECK(error.find("claim the module A") != std::string::npos);
}

ECO_UNIT_TEST("discover/classify-exposed") {
    std::vector<ExposedTest> tests;
    std::string error;
    ECO_CHECK(classifyExposed(kExposed, tests, error));
    ECO_CHECK_EQ(tests.size(), size_t(4));
    if (tests.size() == 4) {
        ECO_CHECK_EQ(tests[0].moduleName + "." + tests[0].name, std::string("Big.Suites.aliased"));
        ECO_CHECK(tests[0].kind == ExposedTest::Kind::Plain);
        ECO_CHECK_EQ(tests[1].moduleName + "." + tests[1].name, std::string("Big.Suites.million"));
        ECO_CHECK(tests[1].kind == ExposedTest::Kind::Indexed);
        ECO_CHECK_EQ(tests[2].moduleName + "." + tests[2].name, std::string("Tests.inferred"));
        ECO_CHECK_EQ(tests[3].moduleName + "." + tests[3].name, std::string("Tests.suite"));
    }
}

ECO_UNIT_TEST("discover/exposed-version-and-shape") {
    std::vector<ExposedTest> tests;
    std::string error;
    ECO_CHECK(!classifyExposed(R"({"version": 2, "modules": []})", tests, error));
    ECO_CHECK(error.find("version 2") != std::string::npos);
    ECO_CHECK(error.find("version 1") != std::string::npos);
    ECO_CHECK(!classifyExposed(R"({"modules": []})", tests, error));
    ECO_CHECK(!classifyExposed("[", tests, error));
    ECO_CHECK(!classifyExposed(R"({"version": 1, "modules": [{"name": "A"}]})", tests, error));
    ECO_CHECK(classifyExposed(R"({"version": 1, "modules": []})", tests, error));
    ECO_CHECK(tests.empty());
}

ECO_UNIT_TEST("generate/runner") {
    std::vector<ExposedTest> tests;
    std::string error;
    classifyExposed(kExposed, tests, error);
    const std::string text = renderRunner(tests);
    const char* const expected = R"(module Runner exposing (main)

import Big.Suites
import Tests
import Eco.Test.Worker
import Test exposing (Test)
import Test.Indexed exposing (IndexedSuite)


plainTests : List Test
plainTests =
    [ Big.Suites.aliased
    , Tests.inferred
    , Tests.suite ]


indexedSuites : List IndexedSuite
indexedSuites =
    [ Big.Suites.million ]


main : Eco.Test.Worker.Program
main =
    Eco.Test.Worker.worker { plain = plainTests, indexed = indexedSuites }
)";
    ECO_CHECK_EQ(text, std::string(expected));
}

ECO_UNIT_TEST("generate/empty-lists") {
    const std::string text = renderRunner({});
    ECO_CHECK(text.find("plainTests =\n    []\n") != std::string::npos);
    ECO_CHECK(text.find("indexedSuites =\n    []\n") != std::string::npos);
    ECO_CHECK(text.find("{{") == std::string::npos);
    const std::string custom = renderRunner("{{ imports }}|[ {{ plain_tests }} ]|[ {{ indexed_suites }} ]",
                                            {ExposedTest{ExposedTest::Kind::Plain, "B", "b"},
                                             ExposedTest{ExposedTest::Kind::Plain, "A", "z"},
                                             ExposedTest{ExposedTest::Kind::Plain, "A", "a"}});
    ECO_CHECK_EQ(custom, std::string("import A\nimport B|[ A.a\n    , A.z\n    , B.b ]|[]"));
}

ECO_UNIT_TEST("generate/initial-tests-module") {
    const std::string text = initialTestsModule();
    ECO_CHECK(text.rfind("module Tests exposing (suite)", 0) == 0);
    ECO_CHECK(text.find("suite : Test") != std::string::npos);
}
