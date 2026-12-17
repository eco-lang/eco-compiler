//===- Project.hpp - The user's elm.json and the generated tests project ----===//
//
// eco cannot build a module that imports a test dependency (`Builder/Deps/Details.elm` `verifyApp`: test
// dependencies are not foreign modules), and `tests/` is not a source directory, so eco-test builds the tests
// in a generated application, as elm-test-rs does. It lives in `<root>/elm-stuff/eco-test/` and holds
// `elm.json`, `src/Runner.elm`, `exposed.json`, eco's build directories and `bin/` (plans/eco-0.3.0-elm-
// explorations-09-eco-test-front-end.md, Design 4).
//
// Its `elm.json` is an application whose source directories are the project's, `tests` and its own `src`,
// and whose dependencies are pinned:
//   - for an application project, the project's own pins: `dependencies` and `test-dependencies` merged,
//     the direct sets into `direct` and the rest into `indirect`;
//   - for a package project, the pins of a scratch application in `<gen>/solve/` into which `eco install`
//     added each dependency and test dependency (`FrontEnd.cpp` runs it; this file builds and checks the
//     texts).
// Both add `eco/test`, given to every eco call with `--local-package`.
//
// Everything here is pure except `findProjectRoot`, `readTextFile` and `writeIfChanged`.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TEST_PROJECT_H
#define ECO_TEST_PROJECT_H

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace Elm::EcoTest {

/**
 * A package version `major.minor.patch`.
 */
struct Version {
    int major = 0;
    int minor = 0;
    int patch = 0;

    // Parses `1.2.3`; returns nothing for anything else.
    static std::optional<Version> parse(const std::string& text);

    // Returns the text `major.minor.patch`.
    std::string toString() const;

    // Compares versions in order of major, minor, patch.
    auto operator<=>(const Version&) const = default;
};

/**
 * A package version range as `elm.json` writes it: `1.0.0 <= v < 2.0.0` (each bound `<=` or `<`).
 */
struct Range {
    Version lower;
    bool lowerInclusive = true;
    Version upper;
    bool upperInclusive = false;

    // Parses a range; returns nothing for anything else.
    static std::optional<Range> parse(const std::string& text);

    // Tells whether `version` is in the range.
    bool contains(const Version& version) const;
};

/**
 * The parts of an `elm.json` that eco-test reads.
 *
 * For an application the dependency maps hold exact versions; for a package, `packageDependencies` and
 * `packageTestDependencies` hold ranges.
 */
struct ElmJson {
    enum class Kind { Application, Package } kind = Kind::Application;
    std::string name;                                         // A package's name.
    std::string version;                                      // A package's version.
    std::vector<std::string> sourceDirectories;               // An application's; `src` for a package.
    std::string elmVersion;                                   // As written.
    std::map<std::string, std::string> direct;                // Application: dependencies.direct.
    std::map<std::string, std::string> indirect;              // Application: dependencies.indirect.
    std::map<std::string, std::string> testDirect;            // Application: test-dependencies.direct.
    std::map<std::string, std::string> testIndirect;          // Application: test-dependencies.indirect.
    std::map<std::string, std::string> packageDependencies;   // Package: dependencies (ranges).
    std::map<std::string, std::string> packageTestDependencies;  // Package: test-dependencies (ranges).
};

// The package eco-test's runner is written against, and the test framework it requires.
inline constexpr const char* kEcoTestPackage = "eco/test";
inline constexpr const char* kTestPackage = "elm-explorations/test";

// Parses an `elm.json`. Returns false with `error` set when the text is not JSON or lacks a field.
bool parseElmJson(const std::string& text, ElmJson& out, std::string& error);

// Walks up from `start` to the first directory holding an `elm.json`.
std::optional<std::filesystem::path> findProjectRoot(const std::filesystem::path& start);

// Returns the generated project's directory for the project at `root`.
std::filesystem::path generatedRootFor(const std::filesystem::path& root);

// Returns the generated project's source directories, as written in its `elm.json`: each of the project's
// (made relative to `genRoot`), then `tests` when `hasTestsDir` and the project does not list it, then
// `src`.
std::vector<std::string> generatedSourceDirectories(const ElmJson& project, const std::filesystem::path& root,
                                                    const std::filesystem::path& genRoot, bool hasTestsDir);

// Returns the absolute directories a test module may be in: the project's source directories and `tests`.
std::vector<std::filesystem::path> testSourceDirectories(const ElmJson& project, const std::filesystem::path& root,
                                                         bool hasTestsDir);

// Checks the version of elm-explorations/test pinned in `pins` (`version`, empty when absent): it must be
// there and in `2.0.0 <= v < 3.0.0`. Returns false with `error` set otherwise.
bool checkTestFramework(const std::string& version, std::string& error);

// Returns the exact version of `name` among an application's four dependency sets, or "".
std::string pinnedVersion(const ElmJson& app, const std::string& name);

// Checks that each package in `required` (eco/test's own dependencies) is pinned in `app`; returns false
// with `error` naming the missing ones.
bool checkRequired(const ElmJson& app, const std::vector<std::string>& required, std::string& error);

// Returns the generated `elm.json` for the application `project`: its pins, merged as the file comment
// says, plus `eco/test` at `ecoTestVersion`, with `sourceDirectories`.
std::string generatedAppElmJson(const ElmJson& project, const std::vector<std::string>& sourceDirectories,
                                const std::string& ecoTestVersion);

// Returns the scratch application's `elm.json` in which a package's dependencies are installed: elm/core
// 1.0.5 and elm/json 1.1.3, the two packages eco requires of every application.
std::string scratchElmJson();

// Checks that every dependency and test dependency of the package `package` is pinned in the solved
// scratch application `solved` at a version inside the package's range. Returns false with `error` listing
// each one that is not.
bool checkPins(const ElmJson& package, const ElmJson& solved, std::string& error);

// Returns the generated `elm.json` for a package project from the solved scratch application `solved`:
// its pins, plus `eco/test` at `ecoTestVersion`, with `sourceDirectories`.
std::string generatedPackageElmJson(const ElmJson& solved, const std::vector<std::string>& sourceDirectories,
                                    const std::string& ecoTestVersion);

// Reads a whole file; returns nothing when it cannot be read.
std::optional<std::string> readTextFile(const std::filesystem::path& path);

// Writes `text` to `path` unless the file already holds exactly that text, creating parent directories.
// Returns false with `error` set on failure. `changed` tells whether the file was written.
bool writeIfChanged(const std::filesystem::path& path, const std::string& text, bool& changed, std::string& error);

} // namespace Elm::EcoTest

#endif // ECO_TEST_PROJECT_H
